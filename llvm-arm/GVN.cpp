//===- GVN.cpp - Global value numbering on LLVM IR ------------------------===//
#include "Passes.h"
#include <algorithm>

namespace arm {
using miniopt::ValueRange;

static bool isAccess(const Instruction *i) { return isa<LoadInst, StoreInst>(i); }

static bool isNumbered(CallTable &calls, const Instruction *i) {
  if (auto *ci = dyn_cast<CallInst>(i))
    return calls.get(*ci).isPure() && !i->getType()->isVoidTy();
  return isa<BinaryOperator, CastInst, UnaryOperator, CmpInst, SelectInst, FreezeInst, GetElementPtrInst,
             ExtractValueInst, InsertValueInst, ExtractElementInst, InsertElementInst, ShuffleVectorInst, PHINode>(i);
}

static uint32_t hashAccess(const Value *pointer, const Type *type, uintptr_t state) {
  uint64_t h = 0;
  for (uint64_t x : {uintptr_t(pointer), uintptr_t(type), state}) {
    h = (h ^ x) * 0x9e3779b97f4a7c15;
    h ^= h >> 32;
  }
  return h;
}

static uint32_t hash(const Instruction *i, uintptr_t state) {
  if (isAccess(i))
    return hashAccess(getLoadStorePointerOperand(i), getLoadStoreType(i), state);
  uint64_t h = 0;
  auto mix = [&](uint64_t x) {
    h = (h ^ x) * 0x9e3779b97f4a7c15;
    h ^= h >> 32;
  };
  mix(uintptr_t(i->getType()) ^ uint64_t(i->getOpcode()) << 56);
  mix(state);
  if (i->isCommutative() && isa<BinaryOperator>(i)) {
    auto [a, b] = std::minmax({i->getOperand(0), i->getOperand(1)});
    mix(uintptr_t(a));
    mix(uintptr_t(b));
    return h;
  }
  for (const Use &v : i->operands())
    mix(uintptr_t(v.get()));
  if (auto *cmp = dyn_cast<CmpInst>(i))
    mix(cmp->getPredicate());
  else if (auto *gep = dyn_cast<GetElementPtrInst>(i))
    mix(uintptr_t(gep->getSourceElementType()));
  else if (auto *ev = dyn_cast<ExtractValueInst>(i))
    for (unsigned j : ev->indices())
      mix(j);
  else if (auto *iv = dyn_cast<InsertValueInst>(i))
    for (unsigned j : iv->indices())
      mix(j);
  else if (auto *sv = dyn_cast<ShuffleVectorInst>(i))
    for (int j : sv->getShuffleMask())
      mix(j);
  return h;
}

bool GVN::isEqual(const Entry &e, const Instruction *i, uintptr_t state) const {
  const Instruction *leader = e.leader;
  if (e.state != state)
    return false;
  if (isAccess(leader) || isAccess(i))
    return isAccess(leader) && isAccess(i) && getLoadStorePointerOperand(leader) == getLoadStorePointerOperand(i) &&
           getLoadStoreType(leader) == getLoadStoreType(i);
  if (leader->getOpcode() != i->getOpcode() || leader->getType() != i->getType() ||
      leader->getNumOperands() != i->getNumOperands() ||
      (isa<PHINode>(leader) && leader->getParent() != i->getParent()))
    return false;
  if (!std::equal(leader->op_begin(), leader->op_end(), i->op_begin()) &&
      !(isa<BinaryOperator>(i) && i->isCommutative() && leader->getOperand(0) == i->getOperand(1) &&
        leader->getOperand(1) == i->getOperand(0)))
    return false;
  switch (i->getOpcode()) {
  case Instruction::ICmp:
  case Instruction::FCmp:
    return cast<CmpInst>(leader)->getPredicate() == cast<CmpInst>(i)->getPredicate();
  case Instruction::GetElementPtr:
    return cast<GetElementPtrInst>(leader)->getSourceElementType() ==
           cast<GetElementPtrInst>(i)->getSourceElementType();
  case Instruction::PHI:
    return std::equal(cast<PHINode>(leader)->block_begin(), cast<PHINode>(leader)->block_end(),
                      cast<PHINode>(i)->block_begin());
  case Instruction::Call: {
    auto *a = cast<CallInst>(leader), *b = cast<CallInst>(i);
    return a->getFunctionType() == b->getFunctionType() && a->getAttributes() == b->getAttributes() &&
           a->getCallingConv() == b->getCallingConv() && a->getTailCallKind() == b->getTailCallKind() &&
           (!isa<FPMathOperator>(a) || a->getFastMathFlags() == b->getFastMathFlags());
  }
  case Instruction::ExtractValue:
    return cast<ExtractValueInst>(leader)->getIndices() == cast<ExtractValueInst>(i)->getIndices();
  case Instruction::InsertValue:
    return cast<InsertValueInst>(leader)->getIndices() == cast<InsertValueInst>(i)->getIndices();
  case Instruction::ShuffleVector:
    return cast<ShuffleVectorInst>(leader)->getShuffleMask() == cast<ShuffleVectorInst>(i)->getShuffleMask();
  default:
    return true;
  }
}

template <class Fn> GVN::Entry &GVN::probe(uint32_t hash, Fn matches) {
  for (uint32_t s = hash;; ++s) {
    Entry &e = table[s & (table.size() - 1)];
    if (!e.leader || (e.hash == hash && matches(e)))
      return e;
  }
}

GVN::Entry &GVN::find(const Instruction *i, uintptr_t state, uint32_t hash) {
  return probe(hash, [&](const Entry &e) { return isEqual(e, i, state); });
}

Instruction *GVN::findLeader(Instruction *i, uintptr_t state) {
  uint32_t h = hash(i, state), older = ~0u;
  Entry &e = find(i, state, h);
  if (e.leader && dt.dominates(dt.number(e.leader), dt.number(i)))
    return e.leader;
  if (e.leader && isAccess(i)) {
    older = older_accesses.size();
    older_accesses.push({e.leader, e.older});
  }
  e = {h, i, state, older};
  return nullptr;
}

GVN::Source GVN::findSource(Value *pointer, Type *type, uintptr_t state, uint32_t block) {
  const Entry &e = probe(hashAccess(pointer, type, state), [&](const Entry &e) {
    return e.state == state && isAccess(e.leader) && getLoadStorePointerOperand(e.leader) == pointer &&
           getLoadStoreType(e.leader) == type;
  });
  uint32_t older = e.older;
  for (Instruction *access = e.leader; access;) {
    if (dt.dominates(dt.number(access), block))
      return {access};
    if (older == ~0u)
      break;
    access = older_accesses[older].i;
    older = older_accesses[older].next;
  }
  auto *def = dyn_cast<Instruction>(pointer);
  uint32_t defined_in = def ? dt.number(def) : 0;
  bool is_phi = state != MemorySSA::entry && MemorySSA::isPhi(state);
  uint32_t written_in = is_phi                      ? MemorySSA::phiBlock(state)
                        : state == MemorySSA::entry ? 0
                                                    : dt.number(reinterpret_cast<Instruction *>(state));
  if (!e.leader)
    block = dt.dominates(defined_in, written_in) ? written_in : defined_in;
  if ((written_in == block && !is_phi) || (defined_in == block && !isa_and_nonnull<PHINode>(def)))
    return {};
  for (uint32_t j = 0; j != joins.size(); ++j)
    if (joins[j].block == block && joins[j].pointer == pointer)
      return {nullptr, j};
  joins.push({block, pointer, 0, nullptr});
  return {nullptr, uint32_t(joins.size() - 1)};
}

// In the order of the phis.
SmallVector<BasicBlock *, 8> GVN::predsOf(BasicBlock *bb) const {
  if (auto *phi = dyn_cast<PHINode>(&bb->front()))
    return {phi->block_begin(), phi->block_end()};
  SmallVector<BasicBlock *, 8> preds;
  for (uint32_t p : dt.preds(dt.number(bb)))
    preds.push_back(dt.rpo[p]);
  return preds;
}

bool GVN::findSources(LoadInst *load, bool is_walk_done) {
  Type *type = load->getType();
  bool is_loop_load = false;
  sources.clear();
  for (uint32_t j = 0; j != joins.size(); ++j) {
    auto [block, pointer, first, value] = joins[j];
    BasicBlock *bb = dt.rpo[block];
    SmallVector<BasicBlock *, 8> preds = predsOf(bb);
    joins[j].first_source = sources.size();
    if (sources.size() + preds.size() > 32)
      return false;
    for (BasicBlock *p : preds) {
      uint32_t from = dt.number(p);
      if (from >= block && !is_walk_done) {
        is_loop_load = true;
        sources.push({});
        continue;
      }
      auto *phi = dyn_cast<PHINode>(pointer);
      Value *address = phi && phi->getParent() == bb ? phi->getIncomingValueForBlock(p) : pointer;
      MemoryRef ref = aa.getRef(address, dl.getTypeStoreSize(type), aa.getRef(load).tag);
      Source s = findSource(address, type, mssa.findClobber(mssa.stateAfter(from), ref), from);
      if (!s.access && s.join == ~0u)
        return false;
      sources.push(s);
    }
  }
  if (is_loop_load)
    loop_loads.push({load, joins[0].block});
  return !is_loop_load;
}

Value *GVN::valueOf(Source s, LoadInst *load) {
  if (s.access) {
    auto *store = dyn_cast<StoreInst>(s.access);
    Value *v = store ? store->getValueOperand() : s.access;
    for (auto it = merged.find(v); it != merged.end(); it = merged.find(v))
      v = it->second;
    if (v != load) {
      if (auto *i = dyn_cast<LoadInst>(v); i && !store && !hasSameFacts(i, load))
        dropFacts(i);
      return v;
    }
    s.join = 0;
  }
  if (joins[s.join].value)
    return joins[s.join].value;
  uint32_t first = joins[s.join].first_source;
  BasicBlock *bb = dt.rpo[joins[s.join].block];
  SmallVector<BasicBlock *, 8> preds = predsOf(bb);
  if (preds.size() == 1)
    return joins[s.join].value = valueOf(sources[first], load);
  PHINode *phi = PHINode::Create(load->getType(), preds.size(), "", bb->begin());
  phi->setDebugLoc(load->getDebugLoc());
  joins[s.join].value = phi;
  for (BasicBlock *p : preds)
    phi->addIncoming(PoisonValue::get(phi->getType()), p);
  for (uint32_t j = 0; j != preds.size(); ++j)
    phi->setIncomingValue(j, valueOf(sources[first + j], load));
  Value *by = nullptr;
  for (Value *v : phi->incoming_values())
    if (v != phi && v != by) {
      if (by) {
        by = nullptr;
        break;
      }
      by = v;
    }
  if (!by) {
    Instruction *leader = findLeader(phi, 0);
    if (!leader)
      return phi;
    if (isa<FPMathOperator>(leader))
      leader->setFastMathFlags({});
    by = leader;
  }
  phi->replaceAllUsesWith(by);
  phi->eraseFromParent();
  for (Join &j : joins)
    if (j.value == phi)
      j.value = by;
  return by;
}

static int compare(const ValueRange &r, const ValueRange &is_true, const ValueRange &is_false) {
  return !r.size ? -1 : is_true.contains(r) ? 1 : is_false.contains(r) ? 0 : -1;
}

static bool isKnown(const Value *v) {
  if (auto *null = dyn_cast<ConstantPointerNull>(v))
    return !null->getType()->getPointerAddressSpace();
  auto *ci = dyn_cast<ConstantInt>(v);
  return ci && ci->getType()->isIntegerTy() && ci->getBitWidth() <= 64;
}
static uint64_t bitsOf(const Value *v) { return isa<ConstantInt>(v) ? cast<ConstantInt>(v)->getZExtValue() : 0; }

static ValueRange getRange(const DataLayout &dl, const ICmpInst *cmp, bool is_true) {
  unsigned p = (is_true ? cmp->getPredicate() : cmp->getInversePredicate()) - CmpInst::ICMP_EQ;
  return {miniopt::Pred(p), bitsOf(cmp->getOperand(1)), unsigned(dl.getTypeSizeInBits(cmp->getOperand(0)->getType()))};
}

int GVN::decide(const Value *x, const ValueRange &is_true, const ValueRange &is_false, uint32_t block) const {
  unsigned limit = 16;
  auto it = facts_of.find(x);
  for (uint32_t i = it == facts_of.end() ? ~0u : it->second; i != ~0u && limit--; i = facts[i].next)
    if (dt.dominates(facts[i].block, block))
      if (int r = compare(facts[i].range, is_true, is_false); r >= 0)
        return r;
  return -1;
}

Value *GVN::decide(ICmpInst *cmp) {
  Value *x = cmp->getOperand(0), *c = cmp->getOperand(1);
  if (isa<Constant>(x) || !isKnown(c))
    return nullptr;
  ValueRange is_true = getRange(dl, cmp, true), is_false = getRange(dl, cmp, false);
  int result = decide(x, is_true, is_false, dt.number(cmp));
  auto *phi = dyn_cast<PHINode>(x);
  if (result < 0 && phi && phi->getNumIncomingValues() <= 8) {
    for (uint32_t i = 0; i != phi->getNumIncomingValues(); ++i) {
      Value *v = phi->getIncomingValue(i);
      BasicBlock *p = phi->getIncomingBlock(i);
      int r = -1;
      if (isKnown(v)) {
        r = evaluate(miniopt::Pred(cmp->getPredicate() - CmpInst::ICMP_EQ), bitsOf(v), bitsOf(c),
                     dl.getTypeSizeInBits(x->getType()));
      } else if (!isa<Constant>(v)) {
        r = decide(v, is_true, is_false, dt.number(p));
        auto *br = dyn_cast<CondBrInst>(p->getTerminator());
        if (r < 0 && br && br->getSuccessor(0) != br->getSuccessor(1))
          if (auto *cond = dyn_cast<ICmpInst>(br->getCondition());
              cond && cond->getOperand(0) == v && isKnown(cond->getOperand(1)))
            r = compare(getRange(dl, cond, br->getSuccessor(0) == phi->getParent()), is_true, is_false);
      }
      if (r < 0 || (result >= 0 && r != result))
        return nullptr;
      result = r;
    }
  }
  return result < 0 ? nullptr : ConstantInt::getBool(cmp->getType(), result);
}

bool GVN::replaceBelow(Edge e, Value *v, Value *by) {
  uint32_t from = dt.number(e.first), to = dt.number(e.second);
  bool changed = false;
  for (Use &u : make_early_inc_range(v->uses())) {
    auto *user = cast<Instruction>(u.getUser());
    auto *phi = dyn_cast<PHINode>(user);
    uint32_t in = dt.number(phi ? phi->getIncomingBlock(u) : user->getParent());
    if (in == from) {
      if (to > from || !phi || phi->getParent() != e.second)
        continue;
    } else if (in == DomTree::none || dt.preds(to).size() != 1 || !dt.dominates(to, in)) {
      continue;
    }
    u.set(by);
    changed = true;
  }
  return changed;
}

bool GVN::propagateEquality(Edge e, Value *cond, bool is_true, unsigned depth) {
  bool changed = false;
  if (auto *cmp = dyn_cast<ICmpInst>(cond)) {
    Value *x = cmp->getOperand(0), *c = cmp->getOperand(1);
    if (!isa<Constant>(x) && isKnown(c)) {
      if (dt.preds(dt.number(e.second)).size() == 1) {
        uint32_t &last = facts_of.try_emplace(x, ~0u).first->second;
        facts.push({getRange(dl, cmp, is_true), dt.number(e.second), last});
        last = facts.size() - 1;
      }
      if (cmp->getPredicate() == (is_true ? CmpInst::ICMP_EQ : CmpInst::ICMP_NE) && isa<ConstantInt>(c) &&
          !x->hasOneUse())
        changed |= replaceBelow(e, x, c);
    }
  }
  if (!isa<Constant>(cond))
    for (Use &u : make_early_inc_range(cond->uses()))
      if (auto *select = dyn_cast<SelectInst>(u.getUser()); select && !u.getOperandNo())
        changed |= replaceBelow(e, select, is_true ? select->getTrueValue() : select->getFalseValue());
  if (!depth--)
    return changed;
  if (auto *select = dyn_cast<SelectInst>(cond))
    for (uint32_t i = 1; i != 3; ++i)
      if (auto *c = dyn_cast<ConstantInt>(select->getOperand(i)); c && c->isOne() != is_true) {
        changed |= propagateEquality(e, select->getCondition(), i == 2, depth);
        changed |= propagateEquality(e, select->getOperand(3 - i), is_true, depth);
        break;
      }
  return changed;
}

bool GVN::isAccessed(const Value *v, uint32_t block) const {
  auto it = accessed_in.find(v);
  return it != accessed_in.end() && dt.dominates(it->second, block);
}

void GVN::recordAccess(const Value *pointer, uint32_t block) {
  while (!isa<Constant>(pointer) && !isAccessed(pointer, block)) {
    accessed_in[pointer] = block;
    auto *gep = dyn_cast<GetElementPtrInst>(pointer);
    if (!gep || !gep->isInBounds())
      break;
    pointer = gep->getPointerOperand();
  }
}

bool GVN::visit(Instruction *i, uintptr_t &state) {
  Value *known = simplify(dl, calls, i);
  if (auto *cmp = dyn_cast<ICmpInst>(i); !known && cmp && !is_null_valid && cmp->isEquality())
    if (auto *null = dyn_cast<ConstantPointerNull>(cmp->getOperand(1));
        null && !null->getType()->getPointerAddressSpace() && isAccessed(cmp->getOperand(0), dt.number(i)))
      known = ConstantInt::getBool(i->getType(), cmp->getPredicate() == CmpInst::ICMP_NE);
  if (auto *cmp = dyn_cast<ICmpInst>(i); !known && cmp)
    known = decide(cmp);
  if (Value *v = known) {
    i->replaceAllUsesWith(v);
    i->eraseFromParent();
    ++stats.simplified;
    return true;
  }
  if (auto *pointer = getLoadStorePointerOperand(i); pointer && !i->isVolatile() && !i->isAtomic())
    recordAccess(pointer, dt.number(i));
  if (auto *load = dyn_cast<LoadInst>(i); load && load->isSimple()) {
    uintptr_t clobber = mssa.findClobber(state, aa.getRef(i));
    joins.clear();
    Source s = findSource(load->getPointerOperand(), load->getType(), clobber, dt.number(i));
    if (!s.access && (s.join == ~0u || !findSources(load, false))) {
      findLeader(i, clobber);
      return false;
    }
    ++(s.access ? stats.loads : stats.merged_loads);
    i->replaceAllUsesWith(valueOf(s, load));
    i->eraseFromParent();
    return true;
  }
  if (auto *store = dyn_cast<StoreInst>(i); store && store->isSimple()) {
    uintptr_t clobber = mssa.findClobber(state, aa.getRef(i));
    const Entry &e = find(i, clobber, hash(i, clobber));
    if (e.leader && dt.dominates(dt.number(e.leader), dt.number(i))) {
      auto *before = dyn_cast<StoreInst>(e.leader);
      if ((before ? before->getValueOperand() : e.leader) == store->getValueOperand()) {
        i->removeFromParent();
        i->dropAllReferences();
        dead_stores.push_back(i);
        ++stats.stores;
        return true;
      }
    }
    state = uintptr_t(i);
    findLeader(i, state);
    return false;
  }

  if (isNumbered(calls, i)) {
    auto *ci = dyn_cast<CallInst>(i);
    bool reads = ci && calls.get(*ci).reads;
    if (Instruction *leader = findLeader(i, reads ? state : 0)) {
      if (!isa<CallInst>(i))
        leader->andIRFlags(i);
      if (!hasSameFacts(leader, i))
        dropFacts(leader);
      i->replaceAllUsesWith(leader);
      // It writes nothing, so no memory state names it.
      i->eraseFromParent();
      ++stats.equal;
      return true;
    }
  }
  if (aa.isClobber(i))
    state = uintptr_t(i);
  return false;
}

bool GVN::run(Function &f) {
  dt.require(f);
  aa.init(f);
  mssa.compute(dt, aa);
  uint32_t count = f.arg_size() + f.getInstructionCount(), size = 64;
  while (size < count)
    size *= 2;
  table.assign(size * 2, {0, nullptr, 0, 0});
  accessed_in.clear();
  facts_of.clear();
  facts.clear();
  older_accesses.clear();
  loop_loads.clear();
  merged.clear();
  is_null_valid = f.nullPointerIsDefined();

  bool changed = false;
  for (uint32_t n : dt.preorder) {
    uintptr_t state = mssa.stateAt(n);
    for (Instruction &i : make_early_inc_range(*dt.rpo[n]))
      changed |= visit(&i, state);
    if (auto *br = dyn_cast<CondBrInst>(dt.rpo[n]->getTerminator()); br && br->getSuccessor(0) != br->getSuccessor(1))
      for (uint32_t i = 0; i != 2; ++i)
        changed |= propagateEquality({dt.rpo[n], br->getSuccessor(i)}, br->getCondition(), !i);
  }
  for (auto [load, block] : loop_loads) {
    joins.clear();
    joins.push({block, load->getPointerOperand(), 0, nullptr});
    if (!findSources(load, true))
      continue;
    Value *v = merged[load] = valueOf({nullptr, 0}, load);
    load->replaceAllUsesWith(v);
    ++stats.merged_loads;
    changed = true;
  }
  if (changed)
    removeDeadInsts(calls, dt.rpo);
  for (Instruction *i : dead_stores)
    i->deleteValue();
  dead_stores.clear();
  return changed;
}
} // namespace arm
