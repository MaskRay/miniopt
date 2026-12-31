//===- Analysis.cpp - Analyses of miniopt on LLVM IR ----------------------===//
#include "Analysis.h"

#include "llvm/IR/Constants.h"
#include "llvm/IR/GlobalIFunc.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Module.h"
#include <algorithm>

namespace arm {
void DomTree::compute(Function &f) {
  of = &f;
  has_frontiers = false;
  up.assign(1, 0);
  numbers.assign(f.getMaxBlockNumber(), none);
  rpo.clear();
  struct Visit {
    BasicBlock *bb;
    unsigned next;
  };
  OwnedVec<Visit> stack;
  stack.push({&f.getEntryBlock(), 0});
  // Positions in the preorder of the walk for now.
  numbers[f.getEntryBlock().getNumber()] = 0;
  while (!stack.empty()) {
    auto &[bb, next] = stack.back();
    Instruction *t = bb->getTerminator();
    if (next == t->getNumSuccessors()) {
      rpo.push(bb);
      stack.pop();
      continue;
    }
    BasicBlock *s = t->getSuccessor(next++);
    if (numbers[s->getNumber()] == none) {
      numbers[s->getNumber()] = up.size();
      up.push(numbers[bb->getNumber()]);
      stack.push({s, 0});
    }
  }
  std::reverse(rpo.begin(), rpo.end());
  uint32_t size = rpo.size();
  pre_of.assign(size, 0);
  order.assign(size, 0);
  for (uint32_t i = 0; i != size; ++i) {
    uint32_t &k = numbers[rpo[i]->getNumber()];
    pre_of[i] = k;
    order[k] = i;
    k = i;
  }

  succ_begin.clear();
  succ_pool.clear();
  pred_begin.assign(size + 1, 0);
  for (BasicBlock *bb : rpo) {
    succ_begin.push(succ_pool.size());
    Instruction *t = bb->getTerminator();
    for (unsigned i = 0, e = t->getNumSuccessors(); i != e; ++i) {
      uint32_t s = number(t->getSuccessor(i));
      succ_pool.push(s);
      ++pred_begin[s];
    }
  }
  succ_begin.push(succ_pool.size());
  for (uint32_t i = 0, sum = 0; i <= size; ++i) {
    sum += pred_begin[i];
    pred_begin[i] = sum;
  }
  pred_pool.assign(succ_pool.size(), 0);
  for (uint32_t i = size; i--;)
    for (uint32_t s : succs(i))
      pred_pool[--pred_begin[s]] = i;

  // Semi-NCA, on preorder numbers.
  dom.clear();
  dom.append(up);
  semi.assign(size, 0);
  least.assign(size, 0);
  for (uint32_t i = 0; i != size; ++i)
    least[i] = i;
  auto eval = [&](uint32_t x, uint32_t t) {
    for (; up[x] > t; x = up[x])
      path.push(x);
    uint32_t top = up[x], min = least[x];
    while (!path.empty()) {
      x = path.pop();
      min = least[x] = std::min(least[x], min);
      up[x] = top;
    }
    return min;
  };
  for (uint32_t i = size; --i;) {
    uint32_t min = i;
    for (uint32_t p : preds(order[i]))
      min = std::min(min, eval(pre_of[p], i));
    semi[i] = least[i] = min;
  }
  for (uint32_t i = 1; i < size; ++i)
    while (dom[i] > semi[i])
      dom[i] = dom[dom[i]];
  idom.assign(size, 0);
  for (uint32_t i = 1; i < size; ++i)
    idom[order[i]] = order[dom[i]];

  enter.assign(size, 1);
  leave.assign(size, 0);
  for (uint32_t i = size; --i;)
    enter[idom[i]] += enter[i];
  leave[0] = enter[0];
  enter[0] = 0;
  OwnedVec<uint32_t> &next = up;
  next.assign(size, 1);
  preorder.assign(size, 0);
  preorder[0] = 0;
  for (uint32_t i = 1; i != size; ++i) {
    uint32_t p = idom[i], subtree = enter[i];
    enter[i] = next[p];
    next[p] += subtree;
    leave[i] = enter[i] + subtree;
    next[i] = enter[i] + 1;
    preorder[enter[i]] = i;
  }
}

void DomTree::requireFrontiers() {
  if (has_frontiers)
    return;
  has_frontiers = true;
  frontier.assign(rpo.size(), none);
  frontier_links.clear();
  for (uint32_t i = 0; i != rpo.size(); ++i) {
    if (preds(i).size() < 2)
      continue;
    for (uint32_t p : preds(i))
      for (uint32_t a = p; a != idom[i]; a = idom[a]) {
        if (frontier[a] != none && frontier_links[frontier[a]].block == i)
          break;
        frontier_links.push({i, frontier[a]});
        frontier[a] = frontier_links.size() - 1;
      }
  }
}

void LoopInfo::compute(const DomTree &dt) {
  loops.clear();
  loop_of.assign(dt.rpo.size(), none);
  for (uint32_t h = dt.rpo.size(); h--;) {
    auto add_preds = [&](uint32_t block) {
      for (uint32_t p : dt.preds(block))
        if (p >= h && dt.dominates(h, p))
          worklist.push(p);
    };
    add_preds(h);
    if (worklist.empty())
      continue;
    uint32_t loop = loops.size();
    loops.push({h, none});
    while (!worklist.empty()) {
      uint32_t n = worklist.pop(), k = loop_of[n];
      if (k == none) {
        loop_of[n] = loop;
        if (n != h)
          add_preds(n);
        continue;
      }
      while (k != loop && loops[k].parent != none)
        k = loops[k].parent;
      if (k == loop)
        continue;
      loops[k].parent = loop;
      add_preds(loops[k].header);
    }
    loop_of[h] = loop;
  }
}

BasicBlock *getPreheader(const DomTree &dt, const LoopInfo &li, uint32_t loop) {
  uint32_t h = li.loops[loop].header, found = DomTree::none;
  for (uint32_t p : dt.preds(h)) {
    if (dt.dominates(h, p))
      continue;
    if (found != DomTree::none || dt.succs(p).size() != 1)
      return nullptr;
    found = p;
  }
  return found == DomTree::none ? nullptr : dt.rpo[found];
}

bool insertPreheaders(Function &f, const DomTree &dt, const LoopInfo &li) {
  bool changed = false;
  for (uint32_t loop = 0; loop != li.loops.size(); ++loop) {
    uint32_t h = li.loops[loop].header;
    BasicBlock *bb = dt.rpo[h];
    if (bb->isLandingPad() || getPreheader(dt, li, loop))
      continue;
    BasicBlock *new_block = BasicBlock::Create(f.getContext(), "", &f);
    auto is_outside = [&](const BasicBlock *p) { return !dt.dominates(h, dt.number(p)); };
    uint32_t num_outside = 0;
    for (uint32_t p : dt.preds(h))
      num_outside += !dt.dominates(h, p);
    for (PHINode &phi : bb->phis()) {
      PHINode *outer = nullptr;
      Value *single = nullptr;
      if (num_outside != 1) {
        outer = PHINode::Create(phi.getType(), num_outside, "", new_block);
        if (isa<FPMathOperator>(outer))
          outer->setFastMathFlags(phi.getFastMathFlags());
      }
      for (unsigned i = 0; i != phi.getNumIncomingValues(); ++i)
        if (BasicBlock *p = phi.getIncomingBlock(i); is_outside(p)) {
          single = phi.getIncomingValue(i);
          if (outer)
            outer->addIncoming(single, p);
        }
      phi.removeIncomingValueIf([&](unsigned i) { return is_outside(phi.getIncomingBlock(i)); },
                                /*DeletePHIIfEmpty=*/false);
      phi.addIncoming(outer ? outer : single, new_block);
    }
    const Instruction *from = nullptr;
    for (uint32_t p : dt.preds(h))
      if (!dt.dominates(h, p)) {
        dt.rpo[p]->getTerminator()->replaceSuccessorWith(bb, new_block);
        from = dt.rpo[p]->getTerminator();
      }
    Instruction *br = UncondBrInst::Create(bb, new_block);
    br->setDebugLoc(from->getDebugLoc());
    changed = true;
  }
  return changed;
}

// Whether `gv` is internal, and only `functions` use it, only to access it.
static bool isUncaptured(const GlobalVariable &gv, const DenseSet<const Function *> &functions) {
  if (!gv.hasLocalLinkage())
    return false;
  SmallVector<const Value *, 8> worklist{&gv};
  while (!worklist.empty())
    for (const Use &u : worklist.pop_back_val()->uses()) {
      const User *user = u.getUser();
      if (auto *i = dyn_cast<Instruction>(user); i && !functions.contains(i->getFunction()))
        return false;
      if (isa<GEPOperator>(user))
        worklist.push_back(user);
      else if (auto *store = dyn_cast<StoreInst>(user); store ? !u.getOperandNo() : !isa<LoadInst, MemIntrinsic>(user))
        return false; // Also a comparison: GVN replaces equal values.
    }
  return true;
}

CallTable::CallTable(const Module &m, const DenseSet<const Function *> &functions) {
  for (const GlobalVariable &gv : m.globals())
    if (arm::isUncaptured(gv, functions))
      uncaptured_variables.insert(&gv);
}

static miniopt::CallInfo getCallInfo(const CallBase &cb) {
  miniopt::CallInfo info;
  info.removable = cb.willReturn() && cb.doesNotThrow() && !cb.mayWriteToMemory();
  // Inaccessible memory is not what a load or store can reach.
  MemoryEffects effects = cb.getMemoryEffects().getWithoutLoc(IRMemLocation::InaccessibleMem);
  info.reads = isRefSet(effects.getModRef());
  // This includes the lifetime markers: the contents are lost.
  info.writes = isModSet(effects.getModRef());
  info.arg_mem_only = effects.onlyAccessesArgPointees();
  info.writes_only_errno = info.writes && !isModSet(effects.getWithoutLoc(IRMemLocation::ErrnoMem).getModRef());
  info.may_not_return = !cb.willReturn();
  info.may_unwind = !cb.doesNotThrow();
  info.may_free = !cb.onlyReadsMemory() && !cb.hasFnAttr(Attribute::NoFree);
  info.is_intrinsic = isa<IntrinsicInst>(cb);
  info.no_inline = cb.isNoInline();
  info.always_inline = cb.hasFnAttr(Attribute::AlwaysInline);
  if (auto *ci = dyn_cast<CallInst>(&cb)) {
    info.no_tail = ci->isNoTailCall();
    info.is_pinned = ci->isMustTailCall() || ci->canReturnTwice();
  }
  info.is_pinned |= cb.cannotDuplicate() || isa<NoAliasScopeDeclInst>(cb) ||
                    cb.getIntrinsicID() == llvm::Intrinsic::vastart ||
                    cb.getIntrinsicID() == llvm::Intrinsic::localescape;
  info.speculatable =
      cb.hasFnAttr(Attribute::Speculatable) && cb.getMemoryEffects().doesNotAccessMemory() && !cb.hasUBImplyingAttrs();
  info.returns_no_alias = cb.hasRetAttr(Attribute::NoAlias);
  // Copies of a scope would have to get new names.
  info.no_duplicate = cb.cannotDuplicate() || cb.isConvergent() || isa<NoAliasScopeDeclInst>(cb);
  for (unsigned i = 0; i != cb.arg_size() && i != 32; ++i)
    if (cb.getArgOperand(i)->getType()->isPointerTy() && cb.doesNotCapture(i))
      info.no_capture |= 1u << i;
  if (auto *mi = dyn_cast<MemIntrinsic>(&cb)) {
    info.dst_align = Log2(mi->getDestAlign().valueOrOne());
    if (auto *mt = dyn_cast<MemTransferInst>(mi))
      info.src_align = Log2(mt->getSourceAlign().valueOrOne());
  }
  if (const Function *callee = cb.getCalledFunction();
      callee && callee->isDeclaration() && isa<CallInst>(cb) && !cb.isNoBuiltin() && !cb.isStrictFP()) {
    LLVMContext &c = cb.getContext();
    Type *double_type = Type::getDoubleTy(c);
    if (callee->getName() == "pow" &&
        cb.getFunctionType() == FunctionType::get(double_type, {double_type, double_type}, /*isVarArg=*/false))
      info.kind = miniopt::Intrinsic::Pow;
    else if (callee->getName() == "strlen" &&
             cb.getFunctionType() == FunctionType::get(Type::getInt64Ty(c), {PointerType::get(c, 0)}, false))
      info.kind = miniopt::Intrinsic::Strlen;
  }
  switch (cb.getIntrinsicID()) {
  case llvm::Intrinsic::lifetime_start:
    info.kind = miniopt::Intrinsic::LifetimeStart;
    break;
  case llvm::Intrinsic::lifetime_end:
    info.kind = miniopt::Intrinsic::LifetimeEnd;
    break;
  case llvm::Intrinsic::memcpy:
    info.kind = miniopt::Intrinsic::Memcpy;
    break;
  case llvm::Intrinsic::memmove:
    info.kind = miniopt::Intrinsic::Memmove;
    break;
  case llvm::Intrinsic::fmuladd:
    info.kind = miniopt::Intrinsic::FMulAdd;
    break;
  case llvm::Intrinsic::memset:
    info.kind = miniopt::Intrinsic::Memset;
    break;
  default:
    break;
  }
  return info;
}

const miniopt::CallInfo &CallTable::get(const CallBase &cb) {
  // The attributes of a callee hold even if its type is not that of the call, but
  // then only those of the function.
  auto *callee = dyn_cast<Function>(cb.getCalledOperand());
  bool is_other_type = callee != cb.getCalledFunction();
  auto [it, is_new] =
      infos[isa<InvokeInst>(cb) + 2 * is_other_type].try_emplace({cb.getAttributes().getRawPointer(), callee});
  if (is_new)
    it->second = getCallInfo(cb);
  return it->second;
}

bool AliasAnalysis::isLocalObject(const Value *v) const {
  if (isa<AllocaInst>(v))
    return true;
  auto *cb = dyn_cast<CallBase>(v);
  return cb && calls.get(*cb).returns_no_alias;
}

bool AliasAnalysis::isIdentified(const Value *v) const {
  if (isa<GlobalObject>(v))
    return !isa<GlobalIFunc>(v);
  if (auto *a = dyn_cast<Argument>(v))
    return a->getType()->isPointerTy() && (a->hasNoAliasAttr() || a->hasByValAttr());
  return isLocalObject(v);
}

void AliasAnalysis::init(const Function &f) {
  captures.clear();
  after_free_of = nullptr;
  const NamedMDNode *n = f.getParent()->getNamedMetadata("llvm.errno.tbaa");
  errno_tag = n && n->getNumOperands() == 1 ? n->getOperand(0) : nullptr;
  is_freestanding = f.hasFnAttribute("no-builtins");
}

bool AliasAnalysis::isUncaptured(const Value *v) const {
  if (!isLocalObject(v))
    return false;
  auto [it, is_new] = captures.try_emplace(v);
  if (is_new)
    it->second = isCaptured(v);
  return !it->second;
}

bool AliasAnalysis::isCaptured(const Value *v) const {
  SmallVector<const Value *, 8> worklist{v};
  while (!worklist.empty())
    for (const Use &u : worklist.pop_back_val()->uses()) {
      auto *i = cast<Instruction>(u.getUser());
      switch (i->getOpcode()) {
      case Instruction::Load:
        if (cast<LoadInst>(i)->isAtomic())
          return true;
        break;
      case Instruction::ICmp:
        break;
      case Instruction::Store:
        if (u.getOperandNo() == 0 || cast<StoreInst>(i)->isAtomic())
          return true;
        break;
      case Instruction::GetElementPtr:
        if (u.getOperandNo() == 0)
          worklist.push_back(i);
        break;
      case Instruction::Call:
      case Instruction::Invoke: {
        auto &cb = cast<CallBase>(*i);
        if (cb.isCallee(&u))
          return true;
        if (cb.isArgOperand(&u))
          if (unsigned k = cb.getArgOperandNo(&u); k >= 32 || !(calls.get(cb).no_capture >> k & 1))
            return true;
        break;
      }
      default:
        return true;
      }
    }
  return false;
}

// The scale of a GEP with one index, as miniopt writes them.
static uint64_t getScale(const DataLayout &dl, const GEPOperator *gep) {
  return dl.getTypeAllocSize(gep->getSourceElementType());
}

MemoryRef AliasAnalysis::getRef(const Value *pointer, uint64_t size, const MDNode *tag) const {
  MemoryRef ref{pointer, 0, size, pointer, tag};
  unsigned limit = 6;
  while (limit) {
    auto *gep = dyn_cast<GetElementPtrInst>(ref.anchor);
    if (!gep)
      break;
    auto *c = dyn_cast<ConstantInt>(gep->getOperand(1));
    if (!c)
      break;
    ref.offset += int64_t(c->getZExtValue() * getScale(dl, cast<GEPOperator>(gep)));
    ref.in_bounds &= gep->isInBounds();
    ref.anchor = gep->getPointerOperand();
    --limit;
  }
  ref.object = ref.anchor;
  while (limit--) {
    auto *gep = dyn_cast<GetElementPtrInst>(ref.object);
    if (!gep)
      break;
    ref.object = gep->getPointerOperand();
  }
  if (auto *ce = dyn_cast<ConstantExpr>(ref.object))
    if (auto *gep = dyn_cast<GEPOperator>(ce)) {
      auto *c = dyn_cast<ConstantInt>(gep->getOperand(1));
      if (c && gep->getNumOperands() == 2 && !gep->getInRange() && isa<GlobalValue>(gep->getPointerOperand())) {
        bool same = ref.anchor == ref.object;
        ref.object = gep->getPointerOperand();
        if (same) {
          ref.anchor = ref.object;
          ref.offset += c->getSExtValue() * int64_t(getScale(dl, gep));
        }
      }
    }
  return ref;
}

MemoryRef AliasAnalysis::getRef(const Instruction *i) const {
  const Value *pointer = getLoadStorePointerOperand(i);
  Type *t = getLoadStoreType(i);
  return getRef(pointer, dl.getTypeAllocSize(t), i->getMetadata(LLVMContext::MD_tbaa));
}

namespace {
// An access tag: base type, accessed type, offset.
struct Tag {
  const MDNode *base, *access;
  uint64_t offset;
  explicit Tag(const MDNode *n)
      : base(dyn_cast<MDNode>(n->getOperand(0))), access(dyn_cast<MDNode>(n->getOperand(1))),
        offset(mdconst::extract<ConstantInt>(n->getOperand(2))->getZExtValue()) {}
};
} // namespace

static const MDNode *getField(const MDNode *type, unsigned i) { return cast<MDNode>(type->getOperand(1 + 2 * i)); }
static unsigned numFields(const MDNode *type) { return type->getNumOperands() / 2; }
static uint64_t getFieldOffset(const MDNode *type, unsigned i) {
  return 2 + 2 * i < type->getNumOperands() ? mdconst::extract<ConstantInt>(type->getOperand(2 + 2 * i))->getZExtValue()
                                            : 0;
}
static const MDNode *getRoot(const MDNode *type) {
  while (numFields(type))
    type = getField(type, 0);
  return type;
}

// clang writes all tags; miniopt treats others as unknown.
static bool isUnderstood(const MDNode *n) {
  return (n->getNumOperands() == 3 || n->getNumOperands() == 4) && isa_and_nonnull<MDNode>(n->getOperand(0)) &&
         isa_and_nonnull<MDString>(cast<MDNode>(n->getOperand(0))->getOperand(0));
}

bool AliasAnalysis::mayAliasTags(const MDNode *a, const MDNode *b) const {
  if (a == b || !a || !b || !isUnderstood(a) || !isUnderstood(b))
    return true;
  Tag ta(a), tb(b);
  auto contains = [&](const Tag &base, const Tag &sub) {
    if (base.access == base.base)
      for (const MDNode *t = sub.access;; t = getField(t, 0)) {
        if (t == base.access)
          return 1;
        if (!numFields(t))
          break;
      }
    const MDNode *t = base.base;
    uint64_t offset = base.offset;
    while (t != sub.base) {
      unsigned n = numFields(t);
      if (!n)
        return -1;
      unsigned k = 1;
      while (k != n && getFieldOffset(t, k) <= offset)
        ++k;
      offset -= getFieldOffset(t, k - 1);
      t = getField(t, k - 1);
    }
    return int(offset == sub.offset || t == base.access || sub.base == sub.access);
  };
  int r = contains(ta, tb);
  if (r < 0)
    r = contains(tb, ta);
  // Types of different languages are not comparable; this is rare.
  return r > 0 || (r < 0 && getRoot(ta.access) != getRoot(tb.access));
}

bool AliasAnalysis::isBehind(const MemoryRef &a, const MemoryRef &b) const {
  return a.in_bounds && a.size && b.size && b.anchor == b.object && !isa<Argument>(b.object) &&
         isIdentified(b.object) && a.offset >= b.offset + int64_t(b.size);
}

bool AliasAnalysis::mayPointTo(const Value *v, const Value *variable) const {
  SmallVector<const Value *, 16> worklist{v};
  for (unsigned j = 0; j != worklist.size(); ++j) {
    if (j == 16)
      return true;
    const Value *i = worklist[j];
    if (i == variable)
      return true;
    auto push = [&](const Value *o) {
      if (!is_contained(worklist, o))
        worklist.push_back(o);
    };
    if (auto *gep = dyn_cast<GEPOperator>(i)) {
      push(gep->getPointerOperand());
    } else if (auto *select = dyn_cast<SelectInst>(i)) {
      push(select->getTrueValue());
      push(select->getFalseValue());
    } else if (auto *phi = dyn_cast<PHINode>(i)) {
      for (const Value *o : phi->incoming_values())
        push(o);
    } else if (!isa<GlobalValue, ConstantPointerNull, UndefValue, Argument, LoadInst, CallBase>(i)) {
      return true;
    }
  }
  return false;
}

bool AliasAnalysis::mayAlias(const MemoryRef &a, const MemoryRef &b) const {
  uint64_t offset_a = a.offset, offset_b = b.offset;
  bool same_anchor = a.anchor == b.anchor;
  if (!same_anchor)
    if (auto *x = dyn_cast<GetElementPtrInst>(a.anchor), *y = dyn_cast<GetElementPtrInst>(b.anchor);
        x && y && x->getOperand(1) == y->getOperand(1) &&
        getScale(dl, cast<GEPOperator>(x)) == getScale(dl, cast<GEPOperator>(y))) {
      MemoryRef base_a = getRef(x->getPointerOperand(), 0, nullptr),
                base_b = getRef(y->getPointerOperand(), 0, nullptr);
      same_anchor = base_a.anchor == base_b.anchor;
      offset_a += base_a.offset;
      offset_b += base_b.offset;
    }
  if (same_anchor) {
    if (a.size && b.size &&
        (int64_t(offset_a) >= int64_t(offset_b) ? offset_a - offset_b >= b.size : offset_b - offset_a >= a.size))
      return false;
  } else if (isBehind(a, b) || isBehind(b, a)) {
    return false;
  } else if (a.object != b.object) {
    if (isIdentified(a.object) && isIdentified(b.object))
      return false;
    if ((isa<Argument>(b.object) && isLocalObject(a.object)) || (isa<Argument>(a.object) && isLocalObject(b.object)))
      return false;
    auto is_hidden = [&](const Value *object, const Value *other) {
      return isa<GlobalValue>(object) ? calls.uncaptured_variables.contains(object) && !mayPointTo(other, object)
                                      : isa<Argument, LoadInst, CallBase, Constant>(other) && isUncaptured(object);
    };
    if (is_hidden(a.object, b.object) || is_hidden(b.object, a.object))
      return false;
  }
  return mayAliasTags(a.tag, b.tag);
}

bool AliasAnalysis::pointsToConstantMemory(const MemoryRef &a) const {
  auto *gv = dyn_cast<GlobalVariable>(a.object);
  return gv && gv->isConstant();
}

bool AliasAnalysis::mayBeFreed(const BasicBlock *bb) const {
  if (after_free_of != bb->getParent()) {
    after_free_of = bb->getParent();
    after_free.clear();
    SmallVector<const BasicBlock *> reached;
    for (const Instruction &i : instructions(*after_free_of)) {
      auto *cb = dyn_cast<CallBase>(&i);
      if ((cb ? calls.get(*cb).may_free : i.isAtomic()) && after_free.insert(i.getParent()).second)
        reached.push_back(i.getParent());
    }
    while (!reached.empty())
      for (const BasicBlock *s : successors(reached.pop_back_val()))
        if (after_free.insert(s).second)
          reached.push_back(s);
  }
  return after_free.contains(bb);
}

bool AliasAnalysis::isDereferenceable(const MemoryRef &a, Align alignment, const BasicBlock *bb) const {
  if (a.anchor != a.object || a.offset < 0 || !a.size)
    return false;
  uint64_t size = 0;
  Align known;
  if (auto *ai = dyn_cast<AllocaInst>(a.object)) {
    if (ai->isArrayAllocation())
      return false;
    size = dl.getTypeAllocSize(ai->getAllocatedType());
    known = ai->getAlign();
  } else if (auto *arg = dyn_cast<Argument>(a.object)) {
    size = arg->hasByValAttr() ? arg->getPassPointeeByValueCopySize(dl)
           : mayBeFreed(bb)    ? 0
                               : arg->getDereferenceableBytes();
    known = arg->getPointerAlignment(dl);
  } else if (auto *gv = dyn_cast<GlobalVariable>(a.object)) {
    if (gv->getValueType()->isSized() && !gv->hasExternalWeakLinkage())
      size = dl.getTypeStoreSize(gv->getValueType());
    known = gv->getPointerAlignment(dl);
  } else {
    return false;
  }
  return uint64_t(a.offset) <= size && a.size <= size - a.offset && known >= alignment &&
         isAligned(alignment, a.offset);
}

bool AliasAnalysis::mayBeErrno(const MemoryRef &ref) const {
  return ref.size <= 4 && !isIdentified(ref.object) && mayAliasTags(ref.tag, errno_tag);
}

bool AliasAnalysis::mayWrite(const Instruction *i, const MemoryRef &ref) const {
  // GVN takes stores that change nothing out of their block.
  if (!i->getParent() || pointsToConstantMemory(ref))
    return false;
  if (auto *store = dyn_cast<StoreInst>(i); store && !store->isAtomic())
    return mayAlias(getRef(i), ref);
  if (!isa<CallBase>(i)) // An atomic, which captures its operands.
    return !isUncaptured(ref.object);
  auto &cb = cast<CallBase>(*i);
  const miniopt::CallInfo info = calls.get(cb);
  if (info.kind == miniopt::Intrinsic::Memcpy || info.kind == miniopt::Intrinsic::Memmove ||
      info.kind == miniopt::Intrinsic::Memset) {
    auto *length = dyn_cast<ConstantInt>(cb.getArgOperand(2));
    return mayAlias(getRef(cb.getArgOperand(0), length ? length->getZExtValue() : 0, nullptr), ref);
  }
  if (info.writes_only_errno && !is_freestanding)
    return mayBeErrno(ref);
  if (!info.arg_mem_only && !isUncaptured(ref.object))
    return true;
  for (const Value *v : cb.args())
    if (v->getType()->isPointerTy() && mayAlias(getRef(v, 0, nullptr), ref))
      return true;
  return false;
}

void MemorySSA::compute(DomTree &d, const AliasAnalysis &a) {
  dt = &d;
  aa = &a;
  before.clear();
  in.assign(d.rpo.size(), unknown);
  out.assign(d.rpo.size(), unknown);
  blocks.clear();
  clobbers.clear();
  clobber_ends.clear();
  for (uint32_t j = 0; j != d.rpo.size(); ++j) {
    size_t begin = clobbers.size();
    for (Instruction &i : *d.rpo[j])
      if (a.isClobber(&i))
        clobbers.push(&i);
    clobber_ends.push(clobbers.size());
    if (clobbers.size() != begin)
      blocks.push(j);
  }
  d.requireFrontiers();
  d.visitFrontiers(blocks, [&](uint32_t n) {
    if (in[n] != unknown)
      return false;
    in[n] = uintptr_t(n) << 1 | 1;
    return true;
  });
  in[0] = entry;
  uint32_t next = 0;
  for (uint32_t i = 0; i != d.rpo.size(); ++i) {
    if (in[i] == unknown)
      in[i] = out[d.idom[i]];
    uintptr_t state = in[i];
    for (; next != clobber_ends[i]; ++next) {
      before[clobbers[next]] = state;
      state = uintptr_t(clobbers[next]);
    }
    out[i] = state;
  }
}

bool MemorySSA::isInvariantIn(const Value *v, uint32_t block) const {
  auto *i = dyn_cast<Instruction>(v);
  if (!i)
    return true;
  uint32_t def = dt->number(i);
  return def != block && dt->dominates(def, block);
}

uintptr_t MemorySSA::skipPhi(uintptr_t state, const MemoryRef &ref, unsigned &budget) {
  if (!isInvariantIn(ref.anchor, phiBlock(state)))
    return state;
  uintptr_t source = unknown;
  worklist.clear();
  visited_phis.clear();
  visited_phis.push(state);
  auto add_preds = [&](uintptr_t phi) {
    for (uint32_t p : dt->preds(phiBlock(phi)))
      worklist.push(out[p]);
  };
  add_preds(state);
  while (!worklist.empty()) {
    uintptr_t s = worklist.pop();
    while (!isPhi(s) && budget && !aa->mayWrite(reinterpret_cast<Instruction *>(s), ref)) {
      s = before.find(reinterpret_cast<Instruction *>(s))->second;
      --budget;
    }
    if (!budget)
      return state;
    if (is_contained(visited_phis, s))
      continue;
    if (s != entry && isPhi(s) && isInvariantIn(ref.anchor, phiBlock(s)) &&
        !dt->dominates(phiBlock(s), phiBlock(state))) {
      --budget;
      visited_phis.push(s);
      add_preds(s);
      continue;
    }
    if (source != unknown && source != s)
      return state;
    source = s;
  }
  return source == unknown ? state : source;
}

uintptr_t MemorySSA::findClobber(uintptr_t state, const MemoryRef &ref) {
  unsigned budget = 100;
  while (state != entry && budget) {
    if (isPhi(state)) {
      uintptr_t source = skipPhi(state, ref, budget);
      if (source == state)
        return state;
      state = source;
      continue;
    }
    auto *i = reinterpret_cast<Instruction *>(state);
    if (aa->mayWrite(i, ref))
      return state;
    state = before.find(i)->second;
    --budget;
  }
  return state;
}

bool isRemovable(CallTable &calls, const Instruction *i) {
  switch (i->getOpcode()) {
  case Instruction::Load:
    return cast<LoadInst>(i)->isSimple();
  case Instruction::Call:
    return calls.get(*cast<CallBase>(i)).removable;
  case Instruction::Store:
  case Instruction::AtomicRMW:
  case Instruction::AtomicCmpXchg:
  case Instruction::Fence:
  case Instruction::LandingPad:
    return false;
  default:
    return !i->isTerminator();
  }
}

bool isSpeculatable(CallTable &calls, const Instruction *i) {
  switch (i->getOpcode()) {
  case Instruction::Call:
    return calls.get(*cast<CallBase>(i)).speculatable;
  case Instruction::UDiv:
  case Instruction::URem: {
    auto *c = dyn_cast<ConstantInt>(i->getOperand(1));
    return c && !c->isZero();
  }
  case Instruction::SDiv:
  case Instruction::SRem:
    return false;
  default:
    return isa<BinaryOperator, CastInst, UnaryOperator, CmpInst, SelectInst, FreezeInst, GetElementPtrInst,
               ExtractValueInst, InsertValueInst, ExtractElementInst, InsertElementInst, ShuffleVectorInst>(i);
  }
}

bool removeDeadInsts(CallTable &calls, const OwnedVec<BasicBlock *> &rpo) {
  bool changed = false;
  for (size_t j = rpo.size(); j--;)
    for (Instruction &i : make_early_inc_range(reverse(*rpo[j])))
      if (i.use_empty() && isRemovable(calls, &i)) {
        i.eraseFromParent();
        changed = true;
      }
  return changed;
}

void dropFacts(Instruction *i) { i->dropUnknownNonDebugMetadata(LLVMContext::MD_tbaa); }

static bool isLoadOrStore(const Instruction *i) { return isa<LoadInst, StoreInst>(i); }

bool hasFacts(const Instruction *i) {
  if (!i->hasMetadataOtherThanDebugLoc())
    return false;
  SmallVector<std::pair<unsigned, MDNode *>, 4> mds;
  i->getAllMetadataOtherThanDebugLoc(mds);
  for (auto &[kind, n] : mds)
    if (kind != LLVMContext::MD_tbaa || !isLoadOrStore(i))
      return true;
  return false;
}

bool hasSameFacts(const Instruction *a, const Instruction *b) {
  if (!a->hasMetadataOtherThanDebugLoc() && !b->hasMetadataOtherThanDebugLoc())
    return true;
  SmallVector<std::pair<unsigned, MDNode *>, 4> x, y;
  a->getAllMetadataOtherThanDebugLoc(x);
  b->getAllMetadataOtherThanDebugLoc(y);
  auto is_tag = [](auto &p) { return p.first == LLVMContext::MD_tbaa; };
  if (isLoadOrStore(a))
    erase_if(x, is_tag);
  if (isLoadOrStore(b))
    erase_if(y, is_tag);
  return x == y;
}
} // namespace arm
