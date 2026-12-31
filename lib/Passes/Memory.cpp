//===- Memory.cpp - Alias queries and memory SSA --------------------------===//
#include "Passes/Memory.h"
#include <algorithm>

namespace miniopt {
bool AliasAnalysis::isLocalObject(OpId v) const {
  const Op &def = (*f)[v];
  return def.opc == Opcode::Alloca || (isCall(def.opc) && m.calls[def.extra].returns_no_alias);
}

// Different identified objects do not overlap.
bool AliasAnalysis::isIdentified(OpId v) const {
  const Op &def = (*f)[v];
  if (def.opc == Opcode::ConstSymbol)
    return m.symbols[def.extra].is_object;
  return isLocalObject(v) || (def.opc == Opcode::Arg && (def.flags & NoAlias));
}

void AliasAnalysis::init(const Func &fn) {
  f = &fn;
  captures.assign(temp, fn.numOps(), Capture::Unknown);
  is_after_free.clear();
}

bool AliasAnalysis::isUncaptured(OpId v) const {
  if (!isLocalObject(v) || uint32_t(v) >= captures.size())
    return false;
  if (captures[v] == Capture::Unknown)
    captures[v] = isCaptured(v) ? Capture::Yes : Capture::No;
  return captures[v] == Capture::No;
}

bool AliasAnalysis::isCaptured(OpId v) const {
  worklist.clear();
  worklist.push(temp, v);
  while (!worklist.empty())
    for (UseRef u : f->uses(worklist.pop())) {
      const Op &user = (*f)[u.user];
      switch (user.opc) {
      case Opcode::Load:
      case Opcode::ICmp:
        break;
      case Opcode::Store:
        if (u.n == 0)
          return true;
        break;
      case Opcode::GEP:
        if (u.n == 0)
          worklist.push(temp, u.user);
        break;
      case Opcode::Call:
      case Opcode::Invoke:
        if (m.calls[user.extra].mayCapture(u.n))
          return true;
        break;
      default:
        return true;
      }
    }
  return false;
}

MemoryRef AliasAnalysis::getRef(OpId pointer, uint64_t size, uint32_t tag) const {
  MemoryRef ref{pointer, 0, size, OpId::None, tag};
  uint64_t offset = 0;
  auto is_constant_gep = [&](OpId v) {
    return (*f)[v].opc == Opcode::GEP && (*f)[f->operand(v, 1)].opc == Opcode::ConstInt;
  };
  unsigned limit = 6; // MaxLookupSearchDepth of LLVM.
  while (limit && is_constant_gep(ref.anchor)) {
    offset += f->constBits(f->operand(ref.anchor, 1)) * (*f)[ref.anchor].extra;
    ref.in_bounds &= ((*f)[ref.anchor].flags & InBounds) != 0;
    ref.anchor = f->operand(ref.anchor, 0);
    --limit;
  }
  ref.object = ref.anchor;
  while (limit-- && (*f)[ref.object].opc == Opcode::GEP)
    ref.object = f->operand(ref.object, 0);
  // Constant expressions carry their offset.
  if (ref.anchor == ref.object && (*f)[ref.object].opc == Opcode::ConstSymbol)
    offset += f->symbolOffset(ref.object);
  ref.offset = offset;
  return ref;
}

MemoryRef AliasAnalysis::getRef(OpId op) const {
  return getRef(pointerOf(*f, op), m.types[accessedType(*f, op)].accessSize(), (*f)[op].extra);
}

// The rule of LLVM's TypeBasedAliasAnalysis.
bool AliasAnalysis::mayAliasTags(uint32_t a, uint32_t b) const {
  if (a == b || !a || !b)
    return true;
  const TBAATag &ta = m.tbaa_tags[a], &tb = m.tbaa_tags[b];
  if (ta.base == ~0u || tb.base == ~0u || m.tbaa_types[ta.access].root != m.tbaa_types[tb.access].root)
    return true;
  // 1: may alias, 0: may not, -1: sub is no part of base.
  auto contains = [&](const TBAATag &base, const TBAATag &sub) {
    if (base.access == base.base)
      for (uint32_t t = sub.access;; t = m.tbaa_fields[m.tbaa_types[t].fields].type) {
        if (t == base.access)
          return 1; // An ancestor of the other type.
        if (!m.tbaa_types[t].num_fields)
          break;
      }
    uint32_t t = base.base;
    uint64_t offset = base.offset;
    while (t != sub.base) {
      const TBAAType &type = m.tbaa_types[t];
      if (!type.num_fields)
        return -1;
      std::span<const TBAAField> fields = m.tbaa_fields.slice(type.fields, type.num_fields);
      uint32_t k = 1;
      while (k != fields.size() && fields[k].offset <= offset)
        ++k;
      offset -= fields[k - 1].offset;
      t = fields[k - 1].type;
    }
    return int(offset == sub.offset || t == base.access || sub.base == sub.access);
  };
  int r = contains(ta, tb);
  if (r < 0)
    r = contains(tb, ta);
  return r > 0;
}

// Whether `b` is at the start of its object, and `a` so far from the start
// of its own that they do not overlap in one object.
bool AliasAnalysis::isBehind(const MemoryRef &a, const MemoryRef &b) const {
  return a.in_bounds && a.size && b.size && b.anchor == b.object && (*f)[b.object].opc != Opcode::Arg &&
         isIdentified(b.object) && a.offset >= b.offset && uint64_t(a.offset) - b.offset >= b.size;
}

// Whether `v` may be an address in the variable `symbol`, which is uncaptured.
// Passes make phis and selects of such addresses.
bool AliasAnalysis::mayPointTo(OpId v, uint32_t symbol) const {
  worklist.clear();
  worklist.push(temp, v);
  for (uint32_t i = 0; i != worklist.size(); ++i) {
    if (i == 16)
      return true;
    OpId op = worklist[i];
    OperandRange operands;
    switch ((*f)[op].opc) {
    case Opcode::GEP:
      operands = f->operands(op).first(1);
      break;
    case Opcode::Select:
      operands = f->operands(op).subspan(1);
      break;
    case Opcode::Phi:
      operands = f->operands(op);
      break;
    case Opcode::ConstSymbol:
      if ((*f)[op].extra == symbol)
        return true;
      continue;
    case Opcode::Arg:
    case Opcode::Load:
    case Opcode::Call:
    case Opcode::Invoke:
      continue;
    default:
      return true;
    }
    for (OpId o : operands)
      if (!contains(worklist, o))
        worklist.push(temp, o);
  }
  return false;
}

bool AliasAnalysis::mayAlias(const MemoryRef &a, const MemoryRef &b) const {
  const Op &oa = (*f)[a.object], &ob = (*f)[b.object];
  auto is_same = [&](OpId x, OpId y) {
    const Op &ox = (*f)[x], &oy = (*f)[y];
    return x == y || (ox.opc == Opcode::ConstSymbol && oy.opc == Opcode::ConstSymbol && ox.extra == oy.extra);
  };
  uint64_t offset_a = a.offset, offset_b = b.offset;
  bool same_anchor = is_same(a.anchor, b.anchor);
  if (const Op &x = (*f)[a.anchor], &y = (*f)[b.anchor]; !same_anchor && x.opc == Opcode::GEP && y.opc == Opcode::GEP &&
                                                         x.extra == y.extra &&
                                                         f->operand(a.anchor, 1) == f->operand(b.anchor, 1)) {
    // One index from two addresses.
    MemoryRef base_a = getRef(f->operand(a.anchor, 0), 0, 0), base_b = getRef(f->operand(b.anchor, 0), 0, 0);
    same_anchor = is_same(base_a.anchor, base_b.anchor);
    offset_a += base_a.offset;
    offset_b += base_b.offset;
  }
  if (same_anchor) {
    // Do not use TBAA if both sizes are known: programs access a struct as another struct with the same fields.
    if (a.size && b.size)
      return int64_t(offset_a) >= int64_t(offset_b) ? offset_a - offset_b < b.size : offset_b - offset_a < a.size;
  } else if (isBehind(a, b) || isBehind(b, a)) {
    return false;
  } else if (!is_same(a.object, b.object)) {
    if (isIdentified(a.object) && isIdentified(b.object))
      return false;
    // An argument points neither to an object that this function creates nor to that of a noalias argument.
    auto is_no_arg = [&](OpId object, const Op &x) { return x.opc != Opcode::ConstSymbol && isIdentified(object); };
    if ((ob.opc == Opcode::Arg && is_no_arg(a.object, oa)) || (oa.opc == Opcode::Arg && is_no_arg(b.object, ob)))
      return false;
    // No pointer from elsewhere points to an object that is not given away.
    auto is_from_elsewhere = [&](Opcode opc) {
      return opc == Opcode::Arg || opc == Opcode::Load || isCall(opc) || isConstant(opc);
    };
    auto is_hidden = [&](const Op &x, OpId object, OpId other) {
      return x.opc == Opcode::ConstSymbol ? m.symbols[x.extra].is_uncaptured && !mayPointTo(other, x.extra)
                                          : is_from_elsewhere((*f)[other].opc) && isUncaptured(object);
    };
    if (is_hidden(oa, a.object, b.object) || is_hidden(ob, b.object, a.object))
      return false;
  }
  return mayAliasTags(a.tag, b.tag);
}

bool AliasAnalysis::pointsToConstantMemory(const MemoryRef &a) const {
  const Op &def = (*f)[a.object];
  return def.opc == Opcode::ConstSymbol && m.symbols[def.extra].is_constant;
}

bool AliasAnalysis::mayBeFreed(BlockId b) const {
  if (is_after_free.empty()) {
    is_after_free.assign(temp, f->numBlocks(), false);
    Vec<BlockId> reached;
    auto visit = [&](BlockId x) {
      if (!std::exchange(is_after_free[x], true))
        reached.push(temp, x);
    };
    for (uint32_t i = 0; i != f->numOps(); ++i)
      if (const Op &def = (*f)[OpId(i)]; isCall(def.opc) && m.calls[def.extra].may_free)
        visit(def.block);
    while (!reached.empty())
      for (BlockId s : f->succs(reached.pop()))
        visit(s);
  }
  return uint32_t(b) >= is_after_free.size() || is_after_free[b];
}

bool AliasAnalysis::isDereferenceable(const MemoryRef &a, unsigned log_align, BlockId b) const {
  if (a.anchor != a.object || a.offset < 0 || !a.size)
    return false;
  const Op &def = (*f)[a.object];
  uint64_t size;
  unsigned align = def.flags & AlignMask;
  if (def.opc == Opcode::Alloca && !def.numOperands()) {
    size = m.types[TypeId(def.extra)].size;
  } else if (def.opc == Opcode::Arg) {
    // The attribute is about the entry of the function.
    size = def.flags & ByVal || !mayBeFreed(b) ? f->dereferenceable(a.object) : 0;
  } else if (def.opc == Opcode::ConstSymbol) {
    size = m.symbols[def.extra].size;
    align = m.symbols[def.extra].align;
  } else {
    return false;
  }
  return uint64_t(a.offset) <= size && a.size <= size - a.offset && align >= log_align &&
         !(a.offset & ((1ull << log_align) - 1));
}

// errno is an int in memory of the C library.
bool AliasAnalysis::mayBeErrno(const MemoryRef &ref) const {
  return ref.size <= 4 && !isIdentified(ref.object) && mayAliasTags(ref.tag, m.errno_tag);
}

bool AliasAnalysis::mayWrite(OpId op, const MemoryRef &ref) const {
  const Op &def = (*f)[op];
  // GVN erases stores that change nothing.
  if (def.opc == Opcode::Dead || pointsToConstantMemory(ref))
    return false;
  if (def.opc == Opcode::Store)
    return mayAlias(getRef(op), ref);
  return m.calls[def.extra].writes_only_errno ? mayBeErrno(ref) : mayReach(op, ref);
}

// Whether `op`, a call, may use `ref`. For a memory intrinsic: may write.
bool AliasAnalysis::mayReach(OpId op, const MemoryRef &ref) const {
  const CallInfo &info = m.calls[(*f)[op].extra];
  OperandRange operands = f->operands(op);
  if (isMemIntrinsic(info.kind)) {
    OpId length = operands[2];
    uint64_t size = (*f)[length].opc == Opcode::ConstInt ? f->constBits(length) : 0;
    return mayAlias(getRef(operands[0], size, 0), ref);
  }
  if (!info.arg_mem_only && !isUncaptured(ref.object))
    return true;
  for (OpId v : operands.first(operands.size() - 1))
    if (m.types[(*f)[v].type].kind == TypeKind::Ptr) {
      MemoryRef arg = getRef(v, 0, 0);
      if (mayAlias(arg, ref))
        return true;
    }
  return false;
}

bool AliasAnalysis::mayAccess(OpId op, const MemoryRef &ref) const {
  const CallInfo &info = m.calls[(*f)[op].extra];
  if ((info.kind == Intrinsic::Memcpy || info.kind == Intrinsic::Memmove) &&
      mayAlias(getRef(f->operand(op, 1), 0, 0), ref))
    return true;
  return (info.reads || info.writes) && !pointsToConstantMemory(ref) && mayReach(op, ref);
}

//===----------------------------------------------------------------------===//

void MemorySSA::compute(const Func &fn, DomTree &d, const AliasAnalysis &a) {
  f = &fn;
  dt = &d;
  aa = &a;
  before.assign(temp, fn.numOps(), unknown);
  in.assign(temp, d.rpo.size(), unknown);
  out.assign(temp, d.rpo.size(), unknown);
  worklist.clear();
  clobbers.clear();
  clobber_ends.clear();
  for (uint32_t i = 0; i != d.rpo.size(); ++i) {
    uint32_t begin = clobbers.size();
    for (OpId op : fn.ops(d.rpo[i]))
      if (a.isClobber(fn[op]))
        clobbers.push(temp, op);
    clobber_ends.push(temp, clobbers.size());
    if (clobbers.size() != begin)
      worklist.push(temp, i);
  }
  d.requireFrontiers(fn);
  d.visitFrontiers(temp, worklist, [&](uint32_t n) {
    if (in[n] != unknown)
      return false;
    in[n] = phi_bit | n;
    return true;
  });
  // The dominator of a block comes before it.
  in[0] = entry;
  uint32_t next = 0;
  for (uint32_t i = 0; i != d.rpo.size(); ++i) {
    if (in[i] == unknown)
      in[i] = out[d.idom[i]];
    uint32_t state = in[i];
    for (; next != clobber_ends[i]; ++next) {
      before[clobbers[next]] = state;
      state = uint32_t(clobbers[next]);
    }
    out[i] = state;
  }
}

// Whether `v` has one value in all the paths that lead back to `block`.
bool MemorySSA::isInvariantIn(OpId v, uint32_t block) const {
  BlockId def = (*f)[v].block;
  return def == BlockId::None || (dt->number[def] != block && dt->dominates(dt->number[def], block));
}

// If every way into the phi `state` comes from one other state and does not
// write to `ref`, that state; else `state`.
uint32_t MemorySSA::skipPhi(uint32_t state, const MemoryRef &ref, unsigned &budget) {
  if (!isInvariantIn(ref.anchor, state & ~phi_bit))
    return state;
  uint32_t source = unknown;
  worklist.clear();
  visited_phis.clear();
  visited_phis.push(temp, state);
  auto add_preds = [&](uint32_t phi) {
    for (BlockId p : f->preds(dt->rpo[phi & ~phi_bit]))
      worklist.push(temp, out[dt->number[p]]);
  };
  add_preds(state);
  while (!worklist.empty()) {
    uint32_t s = worklist.pop();
    while (s != entry && !(s & phi_bit) && budget && !aa->mayWrite(OpId(s), ref)) {
      s = before[OpId(s)];
      --budget;
    }
    if (!budget)
      return state;
    if (contains(visited_phis, s))
      continue;
    if (s != entry && (s & phi_bit) && isInvariantIn(ref.anchor, s & ~phi_bit) &&
        !dt->dominates(s & ~phi_bit, state & ~phi_bit)) {
      --budget;
      visited_phis.push(temp, s);
      add_preds(s);
      continue;
    }
    if (source != unknown && source != s)
      return state;
    source = s;
  }
  return source == unknown ? state : source;
}

uint32_t MemorySSA::findClobber(uint32_t state, const MemoryRef &ref) {
  // MemorySSA's limit in LLVM.
  unsigned budget = 100;
  while (state != entry && budget) {
    if (state & phi_bit) {
      uint32_t source = skipPhi(state, ref, budget);
      if (source == state)
        return state;
      state = source;
      continue;
    }
    if (aa->mayWrite(OpId(state), ref))
      return state;
    state = before[OpId(state)];
    --budget;
  }
  // The budget may end at a store that GVN erased.
  while (!(state & phi_bit) && (*f)[OpId(state)].opc == Opcode::Dead)
    state = before[OpId(state)];
  return state;
}
} // namespace miniopt
