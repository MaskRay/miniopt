//===- GVN.cpp - Global value numbering -----------------------------------===//
#include "Passes/Passes.h"
#include "Passes/Simplify.h"
#include <algorithm>

namespace miniopt {
// The result depends only on the operands, and maybe on the memory.
static bool isNumbered(const ModuleInfo &m, const Op &def) {
  if (def.opc == Opcode::Call)
    return m.calls[def.extra].isPure() && m.types[def.type].kind != TypeKind::Void;
  return isArithmetic(def.opc) || def.opc == Opcode::Phi;
}

static bool hasPred(Opcode opc) { return opc == Opcode::ICmp || opc == Opcode::FCmp; }

static uint32_t hashAccess(OpId pointer, TypeId type, uint32_t state) {
  uint64_t h = (uint64_t(pointer) << 32 | uint32_t(type)) * 0x9e3779b97f4a7c15;
  h = (h ^ h >> 32 ^ state) * 0x9e3779b97f4a7c15;
  return h ^ h >> 32;
}

uint32_t GVN::hash(const Func &f, OpId op, uint32_t state) const {
  const Op &def = f[op];
  if (isAccess(def))
    return hashAccess(pointerOf(f, op), accessedType(f, op), state);
  uint64_t h = 0;
  auto mix = [&](uint64_t x) {
    h = (h ^ x) * 0x9e3779b97f4a7c15;
    h ^= h >> 32;
  };
  mix(uint64_t(def.opc) << 24 | uint32_t(def.type) | uint64_t(state) << 32);
  OperandRange operands = f.operands(op);
  if (operands.size() == 2 && isCommutative(def.opc)) {
    auto [a, b] = std::minmax(operands[0], operands[1]);
    mix(uint64_t(a) << 32 | uint32_t(b));
    return h;
  }
  for (OpId v : operands)
    mix(uint32_t(v));
  if (hasWords(def.opc))
    for (uint32_t w : f.words(op))
      mix(w);
  else
    mix(uint64_t(def.extra) << 32 | (hasPred(def.opc) ? def.flags >> PredShift : 0));
  return h;
}

bool GVN::isEqual(const Func &f, const Entry &e, OpId op, uint32_t state) const {
  if (e.state != state)
    return false;
  const Op &a = f[e.leader], &b = f[op];
  if (isAccess(a) || isAccess(b))
    return isAccess(a) && isAccess(b) && pointerOf(f, e.leader) == pointerOf(f, op) &&
           accessedType(f, e.leader) == accessedType(f, op);
  if (a.opc != b.opc || a.type != b.type || a.numOperands() != b.numOperands() ||
      (a.opc == Opcode::Phi && a.block != b.block))
    return false;
  OperandRange x = f.operands(e.leader), y = f.operands(op);
  if (!std::equal(x.begin(), x.end(), y.begin()) && !(isCommutative(a.opc) && x[0] == y[1] && x[1] == y[0]))
    return false;
  if (hasPred(a.opc))
    return a.flags >> PredShift == b.flags >> PredShift;
  if (hasWords(a.opc))
    return std::ranges::equal(f.words(e.leader), f.words(op));
  return a.extra == b.extra;
}

template <class Fn> GVN::Entry &GVN::probe(uint32_t hash, Fn matches) {
  for (uint32_t s = hash;; ++s) {
    Entry &e = table[s & (table.size() - 1)];
    if (e.leader == OpId::None || (e.hash == hash && matches(e)))
      return e;
  }
}

GVN::Entry &GVN::find(const Func &f, OpId op, uint32_t state, uint32_t hash) {
  return probe(hash, [&](const Entry &e) { return isEqual(f, e, op, state); });
}

void GVN::addLeader(const Func &f, Entry &e, OpId op, uint32_t state, uint32_t hash) {
  uint32_t older = ~0u;
  if (e.leader != OpId::None && isAccess(f[op]))
    older = older_accesses.push(temp, {e.leader, e.older});
  e = {hash, op, state, older};
}

// An equal op that dominates `op`; if there is none, `op` is the leader now.
OpId GVN::findLeader(Func &f, OpId op, uint32_t state) {
  uint32_t h = hash(f, op, state);
  Entry &e = find(f, op, state, h);
  if (e.leader != OpId::None && dt.dominates(dt.number[f[e.leader].block], dt.number[f[op].block]))
    return e.leader;
  addLeader(f, e, op, state, h);
  return OpId::None;
}

// What is in memory at the end of `block`, where `state` is the last clobber.
GVN::Source GVN::findSource(const Func &f, OpId pointer, TypeId type, uint32_t state, uint32_t block) {
  const Entry &e = probe(hashAccess(pointer, type, state), [&](const Entry &e) {
    return e.state == state && isAccess(f[e.leader]) && pointerOf(f, e.leader) == pointer &&
           accessedType(f, e.leader) == type;
  });
  uint32_t older = e.older;
  for (OpId access = e.leader; access != OpId::None;) {
    if (dt.dominates(dt.number[f[access].block], block))
      return {access};
    if (older == ~0u)
      break;
    access = older_accesses[older].op;
    older = older_accesses[older].next;
  }
  const Op &def = f[pointer];
  uint32_t defined_in = def.block == BlockId::None ? 0 : dt.number[def.block];
  bool is_phi = state != MemorySSA::entry && (state & MemorySSA::phi_bit);
  uint32_t written_in = mssa.blockOf(state);
  // Without an access, nothing is known below both.
  if (e.leader == OpId::None)
    block = dt.dominates(defined_in, written_in) ? written_in : defined_in;
  // The start of `block` has to be after the write, and to have the address or
  // its phi.
  if ((written_in == block && !is_phi) || (defined_in == block && def.opc != Opcode::Phi))
    return {};
  for (uint32_t i = 0; i != joins.size(); ++i)
    if (joins[i].block == block && joins[i].pointer == pointer)
      return {OpId::None, i};
  return {OpId::None, joins.push(temp, {block, pointer, 0, OpId::None})};
}

// The address of `load` at the end of predecessor `i` of its block, if it can run
// there instead, or None.
OpId GVN::addressBefore(const Func &f, OpId load, uint32_t i) const {
  const BlockId b = f[load].block, p = f.preds(b)[i];
  const OpId address = f.valueFrom(f.operand(load, 0), b, i);
  if (f.numPreds(b) == 1 || f.numSuccs(p) != 1)
    return OpId::None;
  for (OpId op = f.prev(load); op != OpId::None; op = f.prev(op))
    if (f[op].opc == Opcode::Call && m.calls[f[op].extra].mayStop(false))
      return OpId::None;
  return address;
}

// Finds the sources of the joins on the ways to `op`, a load. False if one is
// not known, or not before the walk is done. If that is so on one way into the
// block of `op` only, a load at its end becomes the source.
bool GVN::findSources(Func &f, OpId op, bool is_walk_done) {
  TypeId type = f[op].type;
  bool is_loop_load = false, is_shared = false;
  uint32_t unknown_way = ~0u;
  sources.clear();
  for (uint32_t i = 0; i != joins.size(); ++i) {
    auto [block, pointer, first, value, way_here] = joins[i];
    BlockId b = dt.rpo[block];
    joins[i].first_source = sources.size();
    if (sources.size() + f.numPreds(b) > 32)
      return false;
    for (uint32_t j = 0; j != f.numPreds(b); ++j) {
      uint32_t from = dt.number[f.preds(b)[j]];
      if (from >= block && !is_walk_done) {
        is_loop_load = true;
        sources.push(temp, {});
        continue;
      }
      OpId address = f[pointer].block == b ? f.operand(pointer, j) : pointer;
      const MemoryRef ref = aa.getRef(address, m.types[type].accessSize(), f[op].extra);
      uint32_t state = mssa.findClobber(mssa.stateAfter(from), ref);
      Source s = findSource(f, address, type, state, from);
      const uint32_t way = i ? way_here : j;
      if (s.access == OpId::None && s.join == ~0u) {
        if (dt.rpo[joins[0].block] != f[op].block || (unknown_way != ~0u && unknown_way != way) ||
            addressBefore(f, op, way) == OpId::None)
          return false;
        unknown_way = way;
      } else if (s.join != ~0u && s.join) {
        is_shared |= joins[s.join].way != ~0u && joins[s.join].way != way;
        joins[s.join].way = way;
      }
      sources.push(temp, s);
    }
  }
  if (is_loop_load) {
    loop_loads.push(temp, {op, joins[0].block});
    return false;
  }
  if (unknown_way != ~0u) {
    if (is_shared)
      return false;
    const Op def = f[op];
    OpId early = f.insert(f.last(f.preds(def.block)[unknown_way]), Opcode::Load, def.type, def.flags,
                          {addressBefore(f, op, unknown_way)}, def.extra);
    f.attachments[early].loc = f.attachments[op].loc;
    sources[joins[0].first_source + unknown_way].access = early;
  }
  return true;
}

// The value of `s` for `op`, a load that finds what is there at the start of
// joins[0]. Makes phis.
OpId GVN::valueOf(Func &f, Source s, OpId op) {
  if (s.access != OpId::None) {
    bool is_store = f[s.access].opc == Opcode::Store;
    OpId v = is_store ? f.operand(s.access, 0) : s.access;
    while (uint32_t(v) < merged.size() && merged[v] != OpId::None)
      v = merged[v];
    if (v != op) {
      // The facts about one of the loads need not hold for the other.
      if (!is_store && f[v].opc == Opcode::Load && f.attachments[v].meta != f.attachments[op].meta)
        f.attachments[v].meta = 0;
      return v;
    }
    s.join = 0;
  }
  if (joins[s.join].value != OpId::None)
    return joins[s.join].value;
  uint32_t first = joins[s.join].first_source;
  BlockId b = dt.rpo[joins[s.join].block];
  if (f.numPreds(b) == 1)
    return joins[s.join].value = valueOf(f, sources[first], op);
  OpId phi = f.insertPhi(f.first(b), f[op].type, 0, f.numPreds(b), f.attachments[op].loc);
  addEntries(f);
  // An operand may depend on it.
  joins[s.join].value = phi;
  for (uint32_t i = 0; i != f.numPreds(b); ++i)
    f.initOperand(phi, i, valueOf(f, sources[first + i], op));
  OpId by = simplify(f, m, phi);
  if (by == OpId::None) {
    by = findLeader(f, phi, 0);
    if (by == OpId::None)
      return phi;
    f[by].flags = 0;
  }
  replace(f, phi, by);
  for (Join &j : joins)
    if (j.value == phi)
      j.value = by;
  return by;
}

// Extends the arrays that are indexed by op to the ops that the pass has inserted.
void GVN::addEntries(const Func &f) {
  while (accessed_in.size() != f.numOps()) {
    accessed_in.push(temp, DomTree::none);
    facts_of.push(temp, ~0u);
    is_condition.push(temp, false);
  }
}

void GVN::replace(Func &f, OpId op, OpId by) {
  if (is_condition[op] && !isConstant(f[by].opc))
    is_condition[by] = true;
  f.replaceAllUses(op, by);
  f.erase(op);
}

// Whether a comparison is true (1) or false (0) for all values of `r`, or
// neither (-1).
static int compare(const ValueRange &r, const ValueRange &is_true, const ValueRange &is_false) {
  return !r.size ? -1 : is_true.contains(r) ? 1 : is_false.contains(r) ? 0 : -1;
}

// Whether a comparison of `x` is true (1), false (0), or not decided (-1) by
// the branches above the end of `block`.
int GVN::decide(OpId x, const ValueRange &is_true, const ValueRange &is_false, uint32_t block) const {
  unsigned limit = 16;
  for (uint32_t i = facts_of[x]; i != ~0u && limit--; i = facts[i].next)
    if (dt.dominates(facts[i].block, block))
      if (int r = compare(facts[i].range, is_true, is_false); r >= 0)
        return r;
  return -1;
}

// Whether `v` is an integer or null.
bool GVN::isKnown(const Func &f, OpId v) const {
  return f[v].opc == Opcode::ConstInt || (f[v].opc == Opcode::ConstNull && m.types[f[v].type].kind == TypeKind::Ptr);
}

// Whether `cmp` is true (1), false (0), or not decided (-1) for `v` at the end of `block`. Looks through up to `depth`
// nested selects.
int GVN::decide(const Func &f, const Comparison &cmp, OpId v, uint32_t block, unsigned depth) const {
  if (isKnown(f, v))
    return evaluate(cmp.pred, f.constBits(v), cmp.c, cmp.bits);
  if (isConstant(f[v].opc))
    return -1;
  const int result = decide(v, cmp.is_true, cmp.is_false, block);
  if (result >= 0 || f[v].opc != Opcode::Select || !depth)
    return result;
  // select (ult v, 64), v, 64 is at most 64.
  int arms[2];
  for (uint32_t i = 0; i != 2; ++i) {
    const OpId arm = f.operand(v, i + 1);
    arms[i] = decideIf(f, cmp, arm, f.operand(v, 0), !i, block, depth - 1);
    if (arms[i] < 0)
      arms[i] = decide(f, cmp, arm, block, depth - 1);
  }
  return arms[0] == arms[1] ? arms[0] : -1;
}

// The same if `cond`, which may be a comparison of `v`, is `holds`.
int GVN::decideIf(const Func &f, const Comparison &cmp, OpId v, OpId cond, bool holds, uint32_t block,
                  unsigned depth) const {
  if (f[cond].opc != Opcode::ICmp)
    return -1;
  const bool is_swapped = f.operand(cond, 0) != v;
  if (f.operand(cond, is_swapped) != v)
    return -1;
  Pred p = holds ? getPred(f[cond]) : invertPred(getPred(f[cond]));
  if (is_swapped)
    p = swapPred(p);
  const OpId bound = f.operand(cond, !is_swapped);
  if (isKnown(f, bound))
    return compare({p, f.constBits(bound), cmp.bits}, cmp.is_true, cmp.is_false);
  if (isEquality(p))
    return -1;
  // v <= bound: if all values from the least one to `bound` give one result, so does v. The same for >=.
  const int result = decide(f, cmp, bound, block, depth);
  if (result < 0)
    return -1;
  const ValueRange &r = result ? cmp.is_true : cmp.is_false;
  const bool is_less = p == Pred::ULT || p == Pred::ULE || p == Pred::SLT || p == Pred::SLE;
  const uint64_t least = isSigned(p) ? 1ull << (cmp.bits - 1) : 0;
  return (is_less ? r.begin : (r.begin + r.size) & r.mask) == least ? result : -1;
}

// The result of ICmp `op` that follows from the branches above, or None.
OpId GVN::decide(Func &f, OpId op, uint32_t block) {
  OpId x = f.operand(op, 0), c = f.operand(op, 1);
  if (isConstant(f[x].opc) || !isKnown(f, c))
    return OpId::None;
  const Comparison cmp(getPred(f[op]), f.constBits(c), m.types[f[x].type].bits);
  int result = decide(f, cmp, x, block);
  if (result < 0 && f[x].opc == Opcode::Phi && f[x].numOperands() <= 8) {
    // Each operand on its edge.
    BlockId b = f[x].block;
    for (uint32_t i = 0; i != f[x].numOperands(); ++i) {
      OpId v = f.operand(x, i), t = f.last(f.preds(b)[i]);
      int r = decide(f, cmp, v, dt.number[f[t].block]);
      if (BlockRange succs = f.succs(f[t].block); r < 0 && f[t].opc == Opcode::CondBr && succs[0] != succs[1])
        r = decideIf(f, cmp, v, f.operand(t, 0), succs[0] == b, dt.number[f[t].block]);
      if (r < 0 || (result >= 0 && r != result))
        return OpId::None;
      result = r;
    }
  }
  return result < 0 ? OpId::None : getInt(f, f[op].type, result);
}

// icmp ne (select c, x, null), null => c, if x is not null
// icmp eq (select c, x, null), null => xor c, true
// Returns the new value of `op`, or None. The arms of the select may also be swapped.
OpId GVN::conditionOf(Func &f, OpId op, uint32_t block) {
  const OpId x = f.operand(op, 0), null = f.operand(op, 1);
  const Pred p = getPred(f[op]);
  if (f[null].opc != Opcode::ConstNull || f.is_null_valid || !isEquality(p) || f[f.operand(x, 0)].type != f[op].type)
    return OpId::None;
  const uint32_t i = 1 + (f.operand(x, 1) == null);
  const OpId v = f.operand(x, i);
  const unsigned bits = m.types[f[x].type].bits;
  if (f.operand(x, 3 - i) != null || isConstant(f[v].opc) ||
      (!isAccessed(f, v, block) && decide(v, {Pred::NE, 0, bits}, {Pred::EQ, 0, bits}, block) != 1))
    return OpId::None;
  const OpId c = f.operand(x, 0);
  if ((p == Pred::NE) == (i == 1))
    return c;
  const OpId opposite = f.insert(op, Opcode::Xor, f[c].type, 0, {c, getInt(f, f[c].type, 1)});
  addEntries(f);
  return opposite;
}

// Replaces the uses of `v` that `e` dominates.
bool GVN::replaceBelow(Func &f, Edge e, OpId v, OpId by) {
  uint32_t from = dt.number[e.from], to = dt.number[e.to];
  bool changed = false;
  for (UseRef u : f.uses(v)) {
    uint32_t in = dt.number[blockOfUse(f, u)];
    if (in == from) {
      // Before a phi that is not of a loop, a constant would take a register more.
      if (to > from || !f.isPhiOf(u.user, e.to))
        continue;
    } else if (f.numPreds(e.to) != 1 || !dt.dominates(to, in)) {
      continue;
    }
    f.setOperand(u.user, u.n, by);
    if (is_condition[v] && !isConstant(f[by].opc))
      is_condition[by] = true;
    changed = true;
  }
  return changed;
}

// Uses that `cond` is `is_true` on `e`.
bool GVN::propagateEquality(Func &f, Edge e, OpId cond, bool is_true, unsigned depth) {
  const Op def = f[cond];
  bool changed = false;
  if (def.opc == Opcode::ICmp) {
    OpId x = f.operand(cond, 0), c = f.operand(cond, 1);
    Pred p = is_true ? getPred(def) : invertPred(getPred(def));
    if (!isConstant(f[x].opc) && isKnown(f, c)) {
      // Also if x has no other use: it may replace an equal value below.
      if (f.numPreds(e.to) == 1) {
        facts.push(temp, {{p, f.constBits(c), m.types[f[x].type].bits}, dt.number[e.to], facts_of[x]});
        facts_of[x] = facts.size() - 1;
      }
      if (p == Pred::EQ && f[c].opc == Opcode::ConstInt && !f.hasOneUse(x))
        changed |= replaceBelow(f, e, x, c);
    }
  }
  // The facts are about comparisons with constants.
  if ((def.opc == Opcode::ICmp || def.opc == Opcode::FCmp) && !isConstant(f[f.operand(cond, 0)].opc) &&
      !isConstant(f[f.operand(cond, 1)].opc)) {
    // x < y => y != 0
    if (const Pred p = is_true ? getPred(def) : invertPred(getPred(def));
        def.opc == Opcode::ICmp && (p == Pred::ULT || p == Pred::UGT) && f.numPreds(e.to) == 1) {
      const OpId v = f.operand(cond, p == Pred::ULT);
      facts.push(temp, {{Pred::NE, 0, m.types[f[v].type].bits}, dt.number[e.to], facts_of[v]});
      facts_of[v] = facts.size() - 1;
    }
    unsigned limit = 16;
    for (UseRef u : f.uses(f.operand(cond, 0))) {
      if (!limit--)
        break;
      if (int r = u.user == cond ? -1 : isImplied(f, u.user, cond, is_true); r >= 0)
        changed |= replaceBelow(f, e, u.user, getInt(f, def.type, r));
    }
  }
  if (!isConstant(def.opc) && is_condition[cond])
    for (UseRef u : f.uses(cond))
      if (u.n == 0 && f[u.user].opc == Opcode::Select)
        changed |= replaceBelow(f, e, u.user, f.operand(u.user, is_true ? 1 : 2));
  if (!depth--)
    return changed;
  if (def.opc == Opcode::Select)
    // The operand that is the other constant was not selected.
    for (uint32_t i = 1; i != 3; ++i)
      if (OpId c = f.operand(cond, i); f[c].opc == Opcode::ConstInt && f.constBits(c) != is_true) {
        changed |= propagateEquality(f, e, f.operand(cond, 0), i == 2, depth);
        changed |= propagateEquality(f, e, f.operand(cond, 3 - i), is_true, depth);
        break;
      }
  return changed;
}

// Whether an access through `v` dominates the current position, in `block`.
bool GVN::isAccessed(const Func &f, OpId v, uint32_t block) const {
  return !isConstant(f[v].opc) && accessed_in[v] != DomTree::none && dt.dominates(accessed_in[v], block);
}

void GVN::recordAccess(Func &f, OpId pointer, uint32_t block) {
  while (!isConstant(f[pointer].opc) && !isAccessed(f, pointer, block)) {
    accessed_in[pointer] = block;
    // It is not null unless its base is.
    if (f[pointer].opc != Opcode::GEP || !(f[pointer].flags & InBounds))
      break;
    pointer = f.operand(pointer, 0);
  }
}

// Returns the only constant that phis and selects which depend on each other have from elsewhere, or None:
// %p = phi [ 0, %entry ], [ %s, %latch ] and %s = select %c, 0, %p => 0
static OpId findOnlyConstant(const Func &f, OpId phi) {
  OpId found[8] = {phi}, c = OpId::None;
  for (uint32_t i = 0, n = 1; i != n; ++i)
    for (OpId v : f.operands(found[i]).subspan(f[found[i]].opc == Opcode::Select)) {
      if (v == c)
        continue;
      const Opcode opc = f[v].opc;
      if (isConstant(opc) ? c != OpId::None : opc != Opcode::Phi && opc != Opcode::Select)
        return OpId::None;
      if (isConstant(opc)) {
        c = v;
      } else if (std::find(found, found + n, v) == found + n) {
        if (n == std::size(found))
          return OpId::None;
        found[n++] = v;
      }
    }
  return c;
}

// `state`: the memory before `op`, then after it.
bool GVN::visit(Func &f, OpId op, uint32_t &state) {
  const Op def = f[op];
  uint32_t block = dt.number[def.block];
  OpId known = simplify(f, m, op);
  if (known == OpId::None && def.opc == Opcode::ICmp && !f.is_null_valid && isEquality(getPred(def)) &&
      f[f.operand(op, 1)].opc == Opcode::ConstNull && m.types[f[f.operand(op, 1)].type].kind == TypeKind::Ptr &&
      isAccessed(f, f.operand(op, 0), block))
    known = getInt(f, def.type, getPred(def) == Pred::NE);
  if (known == OpId::None && def.opc == Opcode::Phi)
    known = findOnlyConstant(f, op);
  if (known == OpId::None && def.opc == Opcode::ICmp)
    known = decide(f, op, block);
  if (known == OpId::None && def.opc == Opcode::ICmp && f[f.operand(op, 0)].opc == Opcode::Select)
    known = conditionOf(f, op, block);
  if (known != OpId::None) {
    replace(f, op, known);
    ++stats.gvn.simplified;
    return true;
  }
  if (isAccess(def) && !(def.flags & Volatile))
    recordAccess(f, pointerOf(f, op), block);

  if (def.opc == Opcode::Load && !(def.flags & Volatile)) {
    uint32_t clobber = mssa.findClobber(state, aa.getRef(op));
    joins.clear();
    Source s = findSource(f, f.operand(op, 0), def.type, clobber, block);
    if (s.access == OpId::None && (s.join == ~0u || !findSources(f, op, false))) {
      findLeader(f, op, clobber);
      return false;
    }
    ++(s.access == OpId::None ? stats.gvn.merged_loads : stats.gvn.loads);
    replace(f, op, valueOf(f, s, op));
    return true;
  }
  if (def.opc == Opcode::Store && !(def.flags & Volatile)) {
    // Whether the last write is the same store. One of another type in between, or
    // before it, changes the type of the memory.
    MemoryRef ref = aa.getRef(op);
    ref.tag = 0;
    const uint32_t clobber = mssa.findClobber(state, ref);
    if (clobber != MemorySSA::entry && !(clobber & MemorySSA::phi_bit) && f[OpId(clobber)].opc == Opcode::Store &&
        std::ranges::equal(f.operands(OpId(clobber)), f.operands(op)) && f[OpId(clobber)].extra == def.extra) {
      f.erase(op);
      ++stats.gvn.stores;
      return true;
    }
    state = uint32_t(op);
    findLeader(f, op, state);
    return false;
  }

  bool changed = false;
  if (isNumbered(m, def)) {
    bool reads = def.opc == Opcode::Call && m.calls[def.extra].reads;
    if (OpId leader = findLeader(f, op, reads ? state : 0); leader != OpId::None) {
      f[leader].flags &= def.flags;
      if (f.attachments[leader].meta != f.attachments[op].meta)
        f.attachments[leader].meta = 0;
      replace(f, op, leader);
      ++stats.gvn.equal;
      changed = true;
    }
  }
  if (aa.isClobber(def))
    state = uint32_t(op);
  return changed;
}

bool GVN::run(Func &f) {
  dt.require(f);
  aa.init(f);
  mssa.compute(f, dt, aa);
  table.assign(temp, std::bit_ceil(std::max(f.numOps(), 64u)) * 2, {0, OpId::None, 0, ~0u});
  accessed_in.assign(temp, f.numOps(), DomTree::none);
  facts_of.assign(temp, f.numOps(), ~0u);
  is_condition.assign(temp, f.numOps(), false);
  for (BlockId b : dt.rpo)
    for (OpId op : f.ops(b))
      if (f[op].opc == Opcode::Select)
        is_condition[f.operand(op, 0)] = true;
  facts.clear();
  older_accesses.clear();
  loop_loads.clear();
  merged.clear();

  bool changed = false;
  for (uint32_t n : dt.preorder) {
    BlockId b = dt.rpo[n];
    uint32_t state = mssa.stateAt(n);
    for (OpId op : f.ops(b))
      changed |= visit(f, op, state);
    const OpId t = f.last(b);
    if (f[t].opc == Opcode::CondBr && f.succs(b)[0] != f.succs(b)[1])
      for (uint32_t i = 0; i != 2; ++i)
        changed |= propagateEquality(f, {b, f.succs(b)[i]}, f.operand(t, 0), !i);
    // The condition is a constant behind a case that is the only way to its block.
    if (f[t].opc == Opcode::Switch && !isConstant(f[f.operand(t, 0)].opc))
      for (uint32_t i = 1; i != f.numSuccs(b) && !f.hasOneUse(f.operand(t, 0)); ++i)
        if (const BlockId to = f.succs(b)[i]; f.numPreds(to) == 1)
          changed |= replaceBelow(f, {b, to}, f.operand(t, 0), f.operand(t, i));
  }
  if (!loop_loads.empty())
    merged.assign(temp, f.numOps(), OpId::None);
  for (auto [op, block] : loop_loads) {
    joins.clear();
    joins.push(temp, {block, f.operand(op, 0), 0, OpId::None});
    if (!findSources(f, op, true))
      continue;
    merged[op] = valueOf(f, {OpId::None, 0}, op);
    f.replaceAllUses(op, merged[op]);
    ++stats.gvn.merged_loads;
    changed = true;
  }
  if (changed)
    f.removeDead(m);
  return changed;
}
} // namespace miniopt
