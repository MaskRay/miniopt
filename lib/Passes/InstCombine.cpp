//===- InstCombine.cpp - Combine instructions -----------------------------===//
#include "Passes/Passes.h"
#include "Passes/Simplify.h"
#include <bit>

namespace miniopt {
// Whether the signed `v` is a value of `bits` bits.
static bool fitsSigned(__int128 v, unsigned bits) {
  return v >= -(__int128(1) << (bits - 1)) && v < __int128(1) << (bits - 1);
}

static bool isExt(Opcode opc) { return opc == Opcode::ZExt || opc == Opcode::SExt; }

// `v` comes before the current op. An operand of a phi may come after it, so
// phis are left to Func::removeDead().
void InstCombine::eraseIfDead(Func &f, OpId v) {
  if (f[v].block == BlockId::None || f[v].opc == Opcode::Dead || f[v].opc == Opcode::Phi || f.hasUses(v) ||
      !isRemovable(m, f[v]))
    return;
  remove(f, v);
}

void InstCombine::remove(Func &f, OpId op) {
  bool is_phi = f[op].opc == Opcode::Phi;
  f.erase(op);
  for (uint32_t i = 0; i != f[op].numOperands() && !is_phi; ++i)
    eraseIfDead(f, f.operand(op, i));
}

bool InstCombine::replace(Func &f, OpId op, Fold kind, OpId by) {
  ++stats.folds[kind];
  f.replaceAllUses(op, by);
  remove(f, op);
  return true;
}

bool InstCombine::change(Func &f, OpId op, Fold kind, Opcode opc, unsigned flags, std::initializer_list<OpId> operands,
                         uint32_t extra) {
  OpId old[5];
  uint32_t num_old = 0;
  assert(f[op].numOperands() <= 5);
  for (OpId v : f.operands(op))
    old[num_old++] = v;
  f.change(op, opc, flags, operands, extra);
  for (uint32_t i = 0; i != num_old; ++i)
    eraseIfDead(f, old[i]);
  ++stats.folds[kind];
  return true;
}

OpId InstCombine::insertNot(Func &f, OpId before, OpId v) {
  TypeId t = f[v].type;
  return f.insert(before, Opcode::Xor, t, 0, {v, getInt(f, t, ~0ull)});
}

// x if `v` is !x, a value of one bit.
static OpId matchNot(const Func &f, const ModuleInfo &m, OpId v) {
  if (f[v].opc != Opcode::Xor || m.types[f[v].type].bits != 1 || f[f.operand(v, 1)].opc != Opcode::ConstInt ||
      !f.constBits(f.operand(v, 1)))
    return OpId::None;
  return f.operand(v, 0);
}

// Returns whether the integer `v` is known to be non-negative. This is an induction over the iterations of loops: the
// phis in `assumed` are taken to be non-negative.
bool InstCombine::isNonNegative(const Func &f, OpId v, const Assumed *assumed, unsigned depth) const {
  const Op &def = f[v];
  for (const Assumed *a = assumed; a; a = a->next)
    if (a->phi == v)
      return true;
  if (!(possibleBits(f, m, v, depth) >> (width(f, v) - 1) & 1))
    return true;
  if (depth == max_depth)
    return false;
  auto operand = [&](uint32_t i) { return isNonNegative(f, f.operand(v, i), assumed, depth + 1); };
  switch (def.opc) {
  case Opcode::Phi: {
    const Assumed all{v, assumed};
    return def.numOperands() <= 4 &&
           std::ranges::all_of(f.operands(v), [&](OpId x) { return isNonNegative(f, x, &all, depth + 1); });
  }
  case Opcode::Add:
  case Opcode::Mul:
    return (def.flags & NSW) && operand(0) && operand(1);
  case Opcode::Shl:
    return (def.flags & NSW) && operand(0);
  case Opcode::SDiv:
    return operand(0) && operand(1);
  case Opcode::UDiv:
  case Opcode::URem:
  case Opcode::LShr:
  case Opcode::SRem:
  case Opcode::AShr:
    return operand(0);
  case Opcode::SExt:
    return isInt(f[f.operand(v, 0)].type) && operand(0);
  case Opcode::Select:
    return operand(1) && operand(2);
  case Opcode::SMin:
  case Opcode::UMax:
    return operand(0) && operand(1);
  case Opcode::SMax:
  case Opcode::UMin:
    return operand(0) || operand(1);
  default:
    return false;
  }
}

// Whether `v` in `bits` bits can be computed from narrow operands, without
// ops that stay beside new ones.
bool InstCombine::canNarrow(const Func &f, OpId v, unsigned bits, unsigned depth) const {
  const Op &def = f[v];
  if (def.opc == Opcode::ConstInt)
    return true;
  if (isExt(def.opc))
    return isInt(f[f.operand(v, 0)].type);
  if (!f.hasOneUse(v) || depth == max_depth)
    return false;
  auto operand = [&](uint32_t i) { return canNarrow(f, f.operand(v, i), bits, depth + 1); };
  auto shifts_less = [&] {
    OpId by = f.operand(v, 1);
    return f[by].opc == Opcode::ConstInt && f.constBits(by) < bits;
  };
  switch (def.opc) {
  case Opcode::Add:
  case Opcode::Sub:
  case Opcode::Mul:
  case Opcode::And:
  case Opcode::Or:
  case Opcode::Xor:
    return operand(0) && operand(1);
  case Opcode::Select:
    return operand(1) && operand(2);
  case Opcode::Shl:
    return shifts_less() && operand(0);
  case Opcode::LShr:
    // No bits come in from above.
    return shifts_less() && operand(0) && !(possibleBits(f, m, f.operand(v, 0)) & ~lowBits(bits));
  default:
    return false;
  }
}

// The low bits of `v` as an integer of type `t`. canNarrow() accepted it.
OpId InstCombine::narrow(Func &f, OpId before, OpId v, TypeId t) {
  const Op def = f[v];
  if (def.opc == Opcode::ConstInt)
    return getInt(f, t, f.constBits(v));
  if (isExt(def.opc)) {
    OpId x = f.operand(v, 0);
    unsigned from = width(f, x), to = m.types[t].bits;
    return from == to ? x : f.insert(before, from < to ? def.opc : Opcode::Trunc, t, 0, {x});
  }
  if (def.opc == Opcode::Select) {
    OpId x = narrow(f, before, f.operand(v, 1), t), y = narrow(f, before, f.operand(v, 2), t);
    return f.insert(before, def.opc, t, 0, {f.operand(v, 0), x, y});
  }
  OpId x = narrow(f, before, f.operand(v, 0), t), y = narrow(f, before, f.operand(v, 1), t);
  return f.insert(before, def.opc, t, 0, {x, y});
}

// Computes the operand of a trunc in fewer bits.
bool InstCombine::foldTrunc(Func &f, OpId op) {
  const Op def = f[op];
  OpId x = f.operand(op, 0);
  unsigned bits = m.types[def.type].bits;
  if (!isBinary(f[x].opc) || (bits != 8 && bits != 16 && bits != 32))
    return false;
  if (canNarrow(f, x, bits, 0))
    return replace(f, op, NarrowArithmetic, narrow(f, op, x, def.type));
  // The bits that a shift moves down.
  if ((f[x].opc != Opcode::LShr && f[x].opc != Opcode::AShr) || !f.hasOneUse(x) || width(f, x) != 64 ||
      f[f.operand(x, 1)].opc != Opcode::ConstInt || f.constBits(f.operand(x, 1)) > 32 - bits ||
      !isBinary(f[f.operand(x, 0)].opc) || !canNarrow(f, f.operand(x, 0), 32, 0))
    return false;
  TypeId int32 = m.getIntType(32);
  OpId y = narrow(f, op, f.operand(x, 0), int32);
  return change(f, op, NarrowArithmetic, Opcode::Trunc, 0,
                {f.insert(op, Opcode::LShr, int32, 0, {y, getInt(f, int32, f.constBits(f.operand(x, 1)))})});
}

// `op`, a binary operator or a cast, has a select of two constants and otherwise only a constant as operands.
bool InstCombine::foldOpOfSelect(Func &f, OpId op) {
  const Op def = f[op];
  const uint32_t num = def.numOperands(), i = f[f.operand(op, 0)].opc != Opcode::Select;
  if (i == num || f[f.operand(op, i)].opc != Opcode::Select ||
      (num == 2 && f[f.operand(op, 1 - i)].opc != Opcode::ConstInt))
    return false;
  const OpId select = f.operand(op, i);
  // With another use of the select there would be two. But a comparison of the new one is its condition or a constant.
  bool is_compared = true;
  for (UseRef u : f.uses(op))
    is_compared &= f[u.user].opc == Opcode::ICmp;
  if (!is_compared && !f.hasOneUse(select))
    return false;
  OpId arms[2], operands[2] = {f.operand(op, 0), f.operand(op, num - 1)};
  for (uint32_t j = 0; j != 2; ++j) {
    operands[i] = f.operand(select, j + 1);
    if (f[operands[i]].opc != Opcode::ConstInt)
      return false;
    const OpId trial = f.create(def.opc, def.type, def.flags, {operands, num});
    f.insertBefore(op, trial);
    arms[j] = simplify(f, m, trial);
    f.erase(trial);
    if (arms[j] == OpId::None || f[arms[j]].opc != Opcode::ConstInt)
      return false;
  }
  return change(f, op, OpOfSelect, Opcode::Select, 0, {f.operand(select, 0), arms[0], arms[1]});
}

bool InstCombine::foldBinary(Func &f, OpId op) {
  const Op def = f[op];
  TypeId t = def.type;
  OpId x = f.operand(op, 0), y = f.operand(op, 1);
  if (isCommutative(def.opc) && isConstant(f[x].opc) && !isConstant(f[y].opc)) {
    uint32_t meta = f.attachments[op].meta;
    change(f, op, ConstantRight, def.opc, def.flags, {y, x});
    f.attachments[op].meta = meta;
    return true;
  }
  if (!isInt(t))
    return false;
  if (foldOpOfSelect(f, op))
    return true;
  unsigned bits = m.types[t].bits;
  if (def.opc == Opcode::Add && x == y && bits > 1)
    return change(f, op, Double, Opcode::Shl, def.flags & (NUW | NSW), {x, getInt(f, t, 1)});
  if (bits == 1 && (def.opc == Opcode::And || def.opc == Opcode::Or) &&
      foldRangeTests(f, op, x, y, def.opc == Opcode::And))
    return true;
  bool is_logic = def.opc == Opcode::And || def.opc == Opcode::Or || def.opc == Opcode::Xor;
  if (is_logic && f[x].opc == Opcode::ZExt && f.hasOneUse(x)) {
    OpId a = f.operand(x, 0), b = OpId::None;
    TypeId small = f[a].type;
    if (f[y].opc == Opcode::ZExt && f.hasOneUse(y) && f[f.operand(y, 0)].type == small)
      b = f.operand(y, 0);
    else if (f[y].opc == Opcode::ConstInt && isInt(small) && f.constBits(y) <= lowBits(m.types[small].bits))
      b = getInt(f, small, f.constBits(y));
    if (b != OpId::None)
      return change(f, op, NarrowLogic, Opcode::ZExt, 0, {f.insert(op, def.opc, small, 0, {a, b})});
  }
  if (def.opc == Opcode::AShr && isNonNegative(f, x))
    return change(f, op, NonNegative, Opcode::LShr, def.flags & Exact, {x, y});
  if ((def.opc == Opcode::SDiv || def.opc == Opcode::SRem) && isNonNegative(f, y) && isNonNegative(f, x))
    return change(f, op, NonNegative, def.opc == Opcode::SDiv ? Opcode::UDiv : Opcode::URem, def.flags & Exact, {x, y});
  auto address_of = [&](OpId v) {
    return f[v].opc == Opcode::PtrToAddr || f[v].opc == Opcode::PtrToInt ? f.operand(v, 0) : OpId::None;
  };
  if (const OpId p = def.opc == Opcode::Sub ? address_of(x) : OpId::None;
      p != OpId::None && f[p].opc == Opcode::GEP && f.operand(p, 0) == address_of(y) && f[f.operand(p, 1)].type == t)
    return change(f, op, PointerDifference, Opcode::Mul, f[p].flags & (NUW | NSW),
                  {f.operand(p, 1), getInt(f, t, f[p].extra)});
  if (def.opc == Opcode::Sub && f[y].opc == Opcode::Mul && f.hasOneUse(y))
    if (OpId d = f.operand(y, 0); (f[d].opc == Opcode::UDiv || f[d].opc == Opcode::SDiv) && f.hasOneUse(d) &&
                                  f.operand(d, 0) == x && f.operand(d, 1) == f.operand(y, 1))
      return change(f, op, RemainderOfDivision, f[d].opc == Opcode::UDiv ? Opcode::URem : Opcode::SRem, 0,
                    {x, f.operand(d, 1)});
  if (def.opc == Opcode::Sub && f[x].opc == Opcode::ConstInt && f.hasOneUse(y)) {
    // C - (Z & C) is ~Z & C, and ~(X + D) is ~D - X.
    const bool is_masked = f[y].opc == Opcode::And && f.operand(y, 1) == x;
    const OpId sum = is_masked ? f.operand(y, 0) : y;
    if (f[sum].opc == Opcode::Add && f[f.operand(sum, 1)].opc == Opcode::ConstInt) {
      const OpId z = f.operand(sum, 0);
      const uint64_t d = f.constBits(f.operand(sum, 1));
      if (!is_masked)
        return change(f, op, SubOfSum, Opcode::Sub, 0, {getInt(f, t, f.constBits(x) - d), z});
      return change(f, op, SubOfMasked, Opcode::And, 0, {f.insert(op, Opcode::Sub, t, 0, {getInt(f, t, ~d), z}), x});
    }
  }
  if (f[y].opc != Opcode::ConstInt)
    return false;
  uint64_t c = f.constBits(y);
  int64_t sc = signExtend(c, bits);
  if (def.opc == Opcode::And) {
    const uint64_t possible = possibleBits(f, m, x);
    if (!(possible & ~c))
      return replace(f, op, UselessMask, x);
    if (!(possible & c))
      return replace(f, op, UselessMask, getInt(f, t, 0));
  }

  // Values of one bit have xor for all of these.
  if (def.opc == Opcode::Sub)
    return change(f, op, SubConstant, Opcode::Add, fitsSigned(-__int128(sc), bits) ? def.flags & NSW : 0,
                  {x, getInt(f, t, -c)});

  if (std::has_single_bit(c) && bits > 1) {
    OpId log = getInt(f, t, std::countr_zero(c));
    if (def.opc == Opcode::Mul)
      return change(f, op, PowerOfTwo, Opcode::Shl, def.flags & (sc < 0 ? NUW : NUW | NSW), {x, log});
    if (def.opc == Opcode::UDiv)
      return change(f, op, PowerOfTwo, Opcode::LShr, def.flags & Exact, {x, log});
    if (def.opc == Opcode::URem)
      return change(f, op, PowerOfTwo, Opcode::And, 0, {x, getInt(f, t, c - 1)});
  }

  if (def.opc == Opcode::Xor && bits == 1 && f.hasOneUse(x)) {
    const Op cmp = f[x];
    if (cmp.opc == Opcode::ICmp)
      return change(f, op, NotOfCompare, Opcode::ICmp, predFlags(invertPred(getPred(cmp))),
                    {f.operand(x, 0), f.operand(x, 1)});
    // Inverting a predicate exchanges all four outcomes.
    if (cmp.opc == Opcode::FCmp)
      return change(f, op, NotOfCompare, Opcode::FCmp, cmp.flags ^ 15u << PredShift,
                    {f.operand(x, 0), f.operand(x, 1)});
  }

  const Op inner = f[x];
  if (!isBinary(inner.opc) || f[f.operand(x, 1)].opc != Opcode::ConstInt)
    return false;
  OpId z = f.operand(x, 0);
  uint64_t c1 = f.constBits(f.operand(x, 1));
  int64_t sc1 = signExtend(c1, bits);
  if (inner.opc == def.opc) {
    unsigned both = def.flags & inner.flags;
    switch (def.opc) {
    case Opcode::Add:
      // If the unsigned sum of the constants wraps, so did one of the ops.
      if (!fitsSigned(__int128(sc) + sc1, bits))
        both &= ~unsigned(NSW);
      return change(f, op, Reassociate, def.opc, both, {z, getInt(f, t, c + c1)});
    case Opcode::Mul:
      return change(f, op, Reassociate, def.opc, 0, {z, getInt(f, t, c * c1)});
    case Opcode::And:
      return change(f, op, Reassociate, def.opc, 0, {z, getInt(f, t, c & c1)});
    case Opcode::Or:
      return change(f, op, Reassociate, def.opc, 0, {z, getInt(f, t, c | c1)});
    case Opcode::Xor:
      return change(f, op, Reassociate, def.opc, 0, {z, getInt(f, t, c ^ c1)});
    case Opcode::Shl:
    case Opcode::LShr:
    case Opcode::AShr:
      if (c >= bits || c1 >= bits)
        return false;
      if (c + c1 < bits)
        return change(f, op, ShiftOfShift, def.opc, both, {z, getInt(f, t, c + c1)});
      if (def.opc != Opcode::AShr)
        return false;
      return change(f, op, ShiftOfShift, def.opc, 0, {z, getInt(f, t, bits - 1)});
    default:
      return false;
    }
  }
  if (def.opc == Opcode::SDiv && (inner.flags & NSW) &&
      ((inner.opc == Opcode::Mul && c1 == c) || (inner.opc == Opcode::Shl && sc > 0 && c1 < bits && c == 1ull << c1)))
    return replace(f, op, DivisionOfProduct, z);
  // Shifts to and fro clear bits.
  if (c != c1 || c >= bits)
    return false;
  if (def.opc == Opcode::LShr && inner.opc == Opcode::Shl)
    return change(f, op, ShiftOfShift, Opcode::And, 0, {z, getInt(f, t, lowBits(bits - c))});
  if (def.opc == Opcode::Shl && (inner.opc == Opcode::LShr || inner.opc == Opcode::AShr))
    return change(f, op, ShiftOfShift, Opcode::And, 0, {z, getInt(f, t, ~lowBits(c))});
  return false;
}

bool InstCombine::foldCast(Func &f, OpId op) {
  const Op def = f[op];
  OpId x = f.operand(op, 0);
  const Op inner = f[x];
  if (def.opc == Opcode::UIToFP && isInt(inner.type) && isNonNegative(f, x))
    return change(f, op, NonNegative, Opcode::SIToFP, def.flags & FMFMask, {x});
  if (!isInt(def.type) || !isInt(inner.type))
    return false;
  if (foldOpOfSelect(f, op))
    return true;
  if (def.opc == Opcode::Trunc && foldTrunc(f, op))
    return true;
  if (inner.opc != Opcode::Trunc && !isExt(inner.opc))
    return false;
  OpId y = f.operand(x, 0);
  if (!isInt(f[y].type))
    return false;
  unsigned to = m.types[def.type].bits, from = width(f, y);
  if (def.opc == Opcode::Trunc) {
    if (inner.opc == Opcode::Trunc)
      return change(f, op, CastOfCast, Opcode::Trunc, def.flags & inner.flags & (NUW | NSW), {y});
    // simplify() has dealt with to == from.
    return to < from ? change(f, op, CastOfCast, Opcode::Trunc, 0, {y})
                     : change(f, op, CastOfCast, inner.opc, inner.flags & NNeg, {y});
  }
  // The bits that the trunc removes are 0:
  // zext (trunc nuw x) => x, trunc nuw x or zext x
  if (def.opc == Opcode::ZExt && inner.opc == Opcode::Trunc && inner.flags & NUW) {
    if (to == from)
      return replace(f, op, CastOfCast, y);
    return change(f, op, CastOfCast, to < from ? Opcode::Trunc : Opcode::ZExt, to < from ? NUW : 0, {y});
  }
  if (def.opc == Opcode::ZExt && inner.opc == Opcode::Trunc && to == from)
    return change(f, op, MaskOfTrunc, Opcode::And, 0, {y, getInt(f, def.type, lowBits(width(f, x)))});
  // The sign bit of a zext is 0.
  if (isExt(def.opc) && (inner.opc == def.opc || inner.opc == Opcode::ZExt))
    return change(f, op, CastOfCast, inner.opc, inner.flags & NNeg, {y});
  return false;
}

// x compared to a ConstInt.
bool InstCombine::foldICmpConstant(Func &f, OpId op) {
  Pred p = getPred(f[op]);
  OpId x = f.operand(op, 0), y = f.operand(op, 1);
  TypeId t = f[x].type;
  unsigned bits = m.types[t].bits;
  uint64_t c = f.constBits(y);
  int64_t sc = signExtend(c, bits);

  auto compare = [&](Fold kind, Pred q, OpId a, uint64_t b) {
    OpId constant = getInt(f, f[a].type, b);
    return change(f, op, kind, Opcode::ICmp, predFlags(q), {a, constant});
  };
  // simplify() has dealt with the constants that would wrap.
  if (bool is_less = p == Pred::ULE || p == Pred::SLE; is_less || p == Pred::UGE || p == Pred::SGE)
    return compare(StrictPredicate, flipStrictness(p), x, is_less ? c + 1 : c - 1);
  if (p == Pred::UGT && !c)
    return compare(StrictPredicate, Pred::NE, x, 0);
  if (p == Pred::ULT && c == 1)
    return compare(StrictPredicate, Pred::EQ, x, 0);
  if (p == Pred::ULT && c == lowBits(bits))
    return compare(StrictPredicate, Pred::NE, x, c);
  if (bits == 1 && isEquality(p)) {
    if ((p == Pred::NE) == !c)
      return replace(f, op, CompareBool, x);
    return change(f, op, CompareBool, Opcode::Xor, 0, {x, getInt(f, t, 1)});
  }

  const Op def = f[x];
  if (isExt(def.opc)) {
    OpId z = f.operand(x, 0);
    unsigned small = width(f, z);
    if (!isInt(f[z].type))
      return false;
    if (def.opc == Opcode::ZExt ? c <= lowBits(small) : fitsSigned(sc, small))
      return compare(CompareExtended, def.opc == Opcode::ZExt ? toUnsigned(p) : p, z, c);
    return false;
  }

  if (def.opc == Opcode::Phi) {
    for (OpId v : f.operands(x))
      if (f[v].opc != Opcode::ConstInt)
        return false;
    OpId phi = f.insertPhi(x, f[op].type, 0, f[x].numOperands(), f.attachments[x].loc);
    for (uint32_t i = 0; i != f[x].numOperands(); ++i) {
      uint64_t v = f.constBits(f.operand(x, i));
      OpId result = getInt(f, f[op].type, evaluate(p, v, c, bits));
      f.initOperand(phi, i, result);
    }
    return replace(f, op, ComparePhi, phi);
  }

  if (def.opc == Opcode::Select) {
    OpId cond = f.operand(x, 0), a = f.operand(x, 1), b = f.operand(x, 2);
    if (f[a].opc != Opcode::ConstInt || f[b].opc != Opcode::ConstInt || f[cond].type != f[op].type)
      return false;
    bool if_true = evaluate(p, f.constBits(a), c, bits), if_false = evaluate(p, f.constBits(b), c, bits);
    if (!if_true && if_false)
      return change(f, op, CompareSelect, Opcode::Xor, 0, {cond, getInt(f, f[cond].type, 1)});
    return replace(f, op, CompareSelect, if_true == if_false ? getInt(f, f[op].type, if_true) : cond);
  }

  // min (z, d) < c => z < c || d < c, and min (z, d) > c => z > c && d > c. The same for max with the other direction.
  if (isMinMax(def.opc) && f[f.operand(x, 1)].opc == Opcode::ConstInt) {
    const OpId z = f.operand(x, 0), d = f.operand(x, 1);
    const Pred q = predOf(def.opc);
    if (isEquality(p)) {
      // simplify() knows the result if no number has it.
      if (c == f.constBits(d)) // min (z, d) != d => z < d
        return compare(CompareMinMax, p == Pred::NE ? q : invertPred(q), z, c);
      if (evaluate(q, c, f.constBits(d), bits))
        return compare(CompareMinMax, p, z, c);
      return replace(f, op, CompareMinMax, getInt(f, f[op].type, p == Pred::NE));
    }
    if (isSigned(p) == isSigned(q)) {
      const bool is_or = p == q, of_constant = evaluate(p, f.constBits(d), c, bits);
      if (of_constant == is_or)
        return replace(f, op, CompareMinMax, getInt(f, f[op].type, of_constant));
      return compare(CompareMinMax, p, z, c);
    }
  }

  if (isSigned(p) && sc >= 0 && (isBinary(def.opc) || isMinMax(def.opc) || def.opc == Opcode::Call) &&
      !(possibleBits(f, m, x) >> (bits - 1) & 1))
    return compare(CompareUnsigned, toUnsigned(p), x, c);
  if (!isBinary(def.opc))
    return false;
  OpId a = f.operand(x, 0), b = f.operand(x, 1);
  bool has_const = f[b].opc == Opcode::ConstInt;
  uint64_t d = has_const ? f.constBits(b) : 0;
  int64_t sd = signExtend(d, bits);
  // (C1 << X) + C2 has few values, so try all.
  const bool is_sum = def.opc == Opcode::Add && has_const;
  if (OpId shl = is_sum ? a : x; f[shl].opc == Opcode::Shl && f[f.operand(shl, 0)].opc == Opcode::ConstInt) {
    auto result = [&](unsigned by) {
      return evaluate(p, ((f.constBits(f.operand(shl, 0)) << by) + (is_sum ? d : 0)) & lowBits(bits), c, bits);
    };
    unsigned by = 1;
    while (by != bits && result(by) == result(0))
      ++by;
    if (by == bits)
      return replace(f, op, CompareShift, getInt(f, f[op].type, result(0)));
  }
  // Shifting back the constant does not lose bits.
  if (def.opc == Opcode::LShr && has_const && d && d < bits && !isEquality(p))
    return compare(CompareShifted, toUnsigned(p), a, toUnsigned(p) == Pred::UGT ? c << d | lowBits(d) : c << d);
  // The product is exact, so the order stays.
  if (def.opc == Opcode::SDiv && has_const && (def.flags & Exact) && sd > 0 && (isSigned(p) || isEquality(p)) &&
      fitsSigned(__int128(sc) * sd, bits))
    return compare(CompareShifted, p, a, c * d);
  if (def.opc == Opcode::Add && has_const) {
    if (isEquality(p) || (isSigned(p) && (def.flags & NSW) && fitsSigned(__int128(sc) - sd, bits)) ||
        (!isSigned(p) && (def.flags & NUW) && c >= d))
      return compare(CompareOffset, p, a, c - d);
    return false;
  }
  if (!isEquality(p))
    return false;
  if (def.opc == Opcode::Xor && has_const)
    return compare(CompareOffset, p, a, c ^ d);
  if (def.opc == Opcode::SRem && has_const && !c && std::has_single_bit(d) && f.hasOneUse(x))
    return compare(CompareMasked, p, f.insert(op, Opcode::And, t, 0, {a, getInt(f, t, d - 1)}), 0);
  if (def.opc == Opcode::And && has_const && f[a].opc == Opcode::LShr && f.hasOneUse(x) &&
      f[f.operand(a, 1)].opc == Opcode::ConstInt)
    if (uint64_t by = f.constBits(f.operand(a, 1)); by < bits)
      return compare(CompareMasked, p, f.insert(op, Opcode::And, t, 0, {f.operand(a, 0), getInt(f, t, d << by)}),
                     c << by);
  if (def.opc == Opcode::Sub && f[a].opc == Opcode::ConstInt)
    return compare(CompareOffset, p, b, f.constBits(a) - c);
  if ((def.opc == Opcode::Xor || def.opc == Opcode::Sub) && !c)
    return change(f, op, CompareToZero, Opcode::ICmp, predFlags(p), {a, b});
  return false;
}

// Returns Z if X > `y` is X >= Z, with the predicate `p` instead of >. `y` is
// Z + 1 or Z - 1 and does not wrap.
static OpId matchNext(const Func &f, const ModuleInfo &m, Pred p, OpId y) {
  const Op &def = f[y];
  if (def.opc != Opcode::Add || !(def.flags & (isSigned(p) ? NSW : NUW)))
    return OpId::None;
  bool is_up = p == Pred::SGE || p == Pred::SLT || p == Pred::UGE || p == Pred::ULT;
  unsigned bits = m.types[def.type].bits;
  OpId c = f.operand(y, 1);
  // In i1, 1 is -1.
  if (f[c].opc != Opcode::ConstInt || (!is_up && !isSigned(p)) || bits == 1)
    return OpId::None;
  return f.constBits(c) == (is_up ? 1 : lowBits(bits)) ? f.operand(y, 0) : OpId::None;
}

bool InstCombine::foldICmp(Func &f, OpId op) {
  Pred p = getPred(f[op]);
  OpId x = f.operand(op, 0), y = f.operand(op, 1);
  if (isConstant(f[x].opc) && !isConstant(f[y].opc))
    return change(f, op, ConstantRight, Opcode::ICmp, predFlags(swapPred(p)), {y, x});
  if (isInt(f[x].type)) {
    if (f[y].opc == Opcode::ConstInt)
      return foldICmpConstant(f, op);
    if (OpId z = matchNext(f, m, p, y); z != OpId::None)
      return change(f, op, CompareNext, Opcode::ICmp, predFlags(flipStrictness(p)), {x, z});
    if (OpId z = matchNext(f, m, swapPred(p), x); z != OpId::None)
      return change(f, op, CompareNext, Opcode::ICmp, predFlags(flipStrictness(p)), {z, y});
    Opcode opc = f[x].opc;
    if (opc != f[y].opc || !isExt(opc))
      return false;
    OpId a = f.operand(x, 0), b = f.operand(y, 0);
    if (f[a].type != f[b].type || !isInt(f[a].type))
      return false;
    return change(f, op, CompareExtended, Opcode::ICmp, predFlags(opc == Opcode::ZExt ? toUnsigned(p) : p), {a, b});
  }
  if (!isEquality(p) || m.types[f[x].type].kind != TypeKind::Ptr)
    return false;
  if (f[x].opc == Opcode::Select && f[y].opc == Opcode::ConstNull)
    for (uint32_t i = 1; i != 3; ++i)
      if (f[f.operand(x, i)].opc == Opcode::ConstNull) {
        // The other operand may be poison if it is not selected, so this is no And.
        OpId operands[] = {f.operand(x, 0), OpId::None, OpId::None};
        OpId test = f.insert(op, Opcode::ICmp, f[op].type, predFlags(p), {f.operand(x, 3 - i), y});
        operands[i] = getInt(f, f[op].type, p == Pred::EQ);
        operands[3 - i] = test;
        change(f, op, CompareSelectNull, Opcode::Select, 0, {operands[0], operands[1], operands[2]});
        visit(f, test);
        return true;
      }
  // The product of index and scale does not wrap, so it has one index.
  auto is_exact = [&](OpId v) { return f[v].opc == Opcode::GEP && (f[v].flags & NSW) && f[v].extra; };
  if (is_exact(y) && !is_exact(x))
    std::swap(x, y);
  if (!is_exact(x))
    return false;
  OpId base = f.operand(x, 0), index = f.operand(x, 1);
  if (base == y)
    return change(f, op, CompareGEP, Opcode::ICmp, predFlags(p), {index, getInt(f, f[index].type, 0)});
  if (is_exact(y) && f.operand(y, 0) == base && f[y].extra == f[x].extra && f[f.operand(y, 1)].type == f[index].type)
    return change(f, op, CompareGEP, Opcode::ICmp, predFlags(p), {index, f.operand(y, 1)});
  return false;
}

// `op` is `a` and, or or, `b`. If both compare one value with constants, and the
// values for which op is true are one range, compares only once.
bool InstCombine::foldRangeTests(Func &f, OpId op, OpId a, OpId b, bool is_and) {
  if (f[a].opc != Opcode::ICmp || f[b].opc != Opcode::ICmp || f[f.operand(a, 1)].opc != Opcode::ConstInt ||
      f[f.operand(b, 1)].opc != Opcode::ConstInt || width(f, f.operand(a, 1)) != width(f, f.operand(b, 1)))
    return false;
  TypeId t = f[f.operand(a, 1)].type;
  unsigned bits = m.types[t].bits;
  // X && Y is !(!X || !Y).
  auto get_range = [&](OpId cmp, OpId &x) {
    Pred p = getPred(f[cmp]);
    ValueRange r(is_and ? invertPred(p) : p, f.constBits(f.operand(cmp, 1)), bits);
    x = f.operand(cmp, 0);
    if (f[x].opc == Opcode::Add && f[f.operand(x, 1)].opc == Opcode::ConstInt) {
      r.begin = (r.begin - f.constBits(f.operand(x, 1))) & r.mask;
      x = f.operand(x, 0);
    }
    return r;
  };
  OpId x, y;
  ValueRange r = get_range(a, x), s = get_range(b, y);
  if (x != y || !r.size || !s.size)
    return false;
  if (((s.begin - r.begin) & r.mask) > r.size)
    std::swap(r, s);
  uint64_t distance = (s.begin - r.begin) & r.mask;
  if (distance > r.size)
    return false;
  if (s.size > r.mask - distance)
    return replace(f, op, CompareRange, getInt(f, f[op].type, !is_and));
  uint64_t begin = r.begin, end = (begin + std::max(r.size, distance + s.size)) & r.mask;
  if (is_and)
    std::swap(begin, end);
  uint64_t size = (end - begin) & r.mask, min = 1ull << (bits - 1);
  auto compare = [&](Pred p, uint64_t c) {
    return change(f, op, CompareRange, Opcode::ICmp, predFlags(p), {x, getInt(f, t, c)});
  };
  if (size == 1)
    return compare(Pred::EQ, begin);
  if (size == r.mask)
    return compare(Pred::NE, end);
  if (!begin || begin == min)
    return compare(begin ? Pred::SLT : Pred::ULT, end);
  if (!end || end == min)
    return compare(end ? Pred::SGT : Pred::UGT, begin - 1);
  if (!f.hasOneUse(a) && !f.hasOneUse(b))
    return false;
  x = f.insert(op, Opcode::Add, t, 0, {x, getInt(f, t, -begin)});
  return compare(Pred::ULT, size);
}

bool InstCombine::foldSelect(Func &f, OpId op) {
  const Op def = f[op];
  OpId cond = f.operand(op, 0), x = f.operand(op, 1), y = f.operand(op, 2);
  if (!isInt(f[cond].type))
    return false;
  if (OpId z = matchNot(f, m, cond); z != OpId::None && !f.attachments[op].meta)
    return change(f, op, SelectNot, Opcode::Select, def.flags, {z, y, x});
  if (def.type == f[cond].type) {
    if (f[y].opc == Opcode::ConstInt && !f.constBits(y) && foldRangeTests(f, op, cond, x, true))
      return true;
    if (f[x].opc == Opcode::ConstInt && f.constBits(x) && foldRangeTests(f, op, cond, y, false))
      return true;
  }
  if (foldToMinMax(f, op))
    return true;
  if (f[x].opc != Opcode::ConstInt || f[y].opc != Opcode::ConstInt)
    return false;
  uint64_t a = f.constBits(x), b = f.constBits(y);
  unsigned bits = m.types[def.type].bits;
  if (bits == 1) // simplify() has dealt with (true, false).
    return change(f, op, SelectBool, Opcode::Xor, 0, {cond, getInt(f, f[cond].type, 1)});
  if (!b && a == 1)
    return change(f, op, SelectBool, Opcode::ZExt, 0, {cond});
  if (!b && a == lowBits(bits))
    return change(f, op, SelectBool, Opcode::SExt, 0, {cond});
  if (!a && b == 1)
    return change(f, op, SelectBool, Opcode::ZExt, 0, {insertNot(f, op, cond)});
  return false;
}

// select (x < y), x, y => min (x, y)
// select (x < c), x, c - 1 => min (x, c - 1)
// select (x < y), ext x, ext y => ext (min (x, y))
bool InstCombine::foldToMinMax(Func &f, OpId op) {
  const OpId cond = f.operand(op, 0);
  OpId a = f.operand(op, 1), b = f.operand(op, 2);
  if (f[cond].opc != Opcode::ICmp || !isInt(f[op].type) || f.attachments[op].meta || isEquality(getPred(f[cond])))
    return false;
  // The select is x if x p y, or else `other`.
  Pred p = getPred(f[cond]);
  OpId x = f.operand(cond, 0), y = f.operand(cond, 1);
  const TypeId type = f[x].type;
  if (!isInt(type) || width(f, x) == 1)
    return false;
  const unsigned bits = width(f, x);
  const Opcode ext = type == f[op].type ? Opcode::Dead : isSigned(p) ? Opcode::SExt : Opcode::ZExt;
  if (ext != Opcode::Dead)
    for (OpId *v : {&a, &b}) {
      if (f[*v].opc == ext && f[f.operand(*v, 0)].type == type)
        *v = f.operand(*v, 0);
      else if (f[*v].opc == Opcode::ConstInt &&
               (ext == Opcode::ZExt ? f.constBits(*v) <= lowBits(bits)
                                    : fitsSigned(signExtend(f.constBits(*v), width(f, op)), bits)))
        *v = getInt(f, type, f.constBits(*v));
      else
        return false;
    }
  if (isConstant(f[x].opc))
    std::swap(x, y), p = swapPred(p);
  // max (min (x, d), c) after CompareMinMax: select (x > c), min (x, d), c
  for (OpId v : {a, b})
    if (a != x && b != x && isMinMax(f[v].opc) && f.operand(v, 0) == x && f[y].opc == Opcode::ConstInt &&
        f[f.operand(v, 1)].opc == Opcode::ConstInt && isSigned(p) == isSigned(predOf(f[v].opc))) {
      const Pred q = predOf(f[v].opc);
      const bool is_or = p == q || p == flipStrictness(q);
      if (evaluate(p, f.constBits(f.operand(v, 1)), f.constBits(y), bits) != is_or)
        x = v;
    }
  OpId other = b;
  if (a != x) {
    if (b != x)
      return false;
    other = a, p = invertPred(p);
  }
  const Pred strict = p == Pred::ULE || p == Pred::UGE || p == Pred::SLE || p == Pred::SGE ? flipStrictness(p) : p;
  if (other != y) {
    // x < c is x <= c - 1, and x <= c is x < c + 1. simplify() has dealt with a c for which that wraps.
    if (f[y].opc != Opcode::ConstInt || f[other].opc != Opcode::ConstInt)
      return false;
    const bool is_less = strict == Pred::ULT || strict == Pred::SLT;
    const uint64_t c = f.constBits(y), next = (is_less == (p == strict) ? c - 1 : c + 1) & lowBits(bits);
    if (f.constBits(other) != next)
      return false;
  }
  const Opcode opc = strict == Pred::SLT   ? Opcode::SMin
                     : strict == Pred::SGT ? Opcode::SMax
                     : strict == Pred::ULT ? Opcode::UMin
                                           : Opcode::UMax;
  if (ext == Opcode::Dead)
    return change(f, op, MinMax, opc, 0, {x, other});
  return change(f, op, MinMax, ext, 0, {f.insert(op, opc, type, 0, {x, other})});
}

bool InstCombine::foldMinMax(Func &f, OpId op) {
  const Op def = f[op];
  const OpId x = f.operand(op, 0), y = f.operand(op, 1);
  if (!isInt(def.type))
    return false;
  if (isConstant(f[x].opc) && !isConstant(f[y].opc))
    return change(f, op, ConstantRight, def.opc, 0, {y, x});
  const bool is_constant = f[y].opc == Opcode::ConstInt;
  // simplify() has dealt with a constant that does not matter.
  if (is_constant && f[x].opc == def.opc && f[f.operand(x, 1)].opc == Opcode::ConstInt)
    return change(f, op, MinMaxConstant, def.opc, 0, {f.operand(x, 0), y});
  const bool is_signed = def.opc == Opcode::SMin || def.opc == Opcode::SMax;
  const Opcode unsigned_opc = is_signed ? Opcode(int(def.opc) + 2) : def.opc;
  if (const Opcode ext = f[x].opc; isExt(ext) && isInt(f[f.operand(x, 0)].type) && f.hasOneUse(x)) {
    const OpId a = f.operand(x, 0);
    const unsigned small = width(f, a);
    OpId b = OpId::None;
    if (f[y].opc == ext && f[f.operand(y, 0)].type == f[a].type)
      b = f.operand(y, 0);
    else if (is_constant && (ext == Opcode::ZExt ? f.constBits(y) <= lowBits(small)
                                                 : fitsSigned(signExtend(f.constBits(y), width(f, op)), small)))
      b = getInt(f, f[a].type, f.constBits(y));
    if (b != OpId::None && small > 1) {
      const OpId narrow = f.insert(op, ext == Opcode::ZExt ? unsigned_opc : def.opc, f[a].type, 0, {a, b});
      return change(f, op, MinMaxExtended, ext, 0, {narrow});
    }
  }
  if (is_signed && isNonNegative(f, y) && isNonNegative(f, x))
    return change(f, op, MinMaxUnsigned, unsigned_opc, 0, {x, y});
  return false;
}

// Lets addresses that differ by a constant share the variable part.
bool InstCombine::splitOffset(Func &f, OpId op) {
  const Op def = f[op];
  OpId base = f.operand(op, 0), index = f.operand(op, 1);
  const Op ext = f[index];
  bool is_ext = isExt(ext.opc);
  OpId sum = is_ext ? f.operand(index, 0) : index;
  if (f[sum].opc != Opcode::Add || !f.hasOneUse(index) || !f.hasOneUse(sum) || !isInt(ext.type) ||
      width(f, index) != 64 || f[f.operand(sum, 1)].opc != Opcode::ConstInt)
    return false;
  OpId x = f.operand(sum, 0);
  unsigned bits = width(f, sum);
  uint64_t c = f.constBits(f.operand(sum, 1)), max = possibleBits(f, m, x);
  // If both parts go up, the address between them is in bounds as well.
  bool goes_up;
  if (ext.opc == Opcode::ZExt) {
    if (!(f[sum].flags & NUW) && max > lowBits(bits) - c)
      return false;
    goes_up = true;
  } else {
    if (is_ext && !(f[sum].flags & NSW))
      return false;
    goes_up = (f[sum].flags & NSW) && c <= lowBits(bits - 1) && max <= lowBits(bits - 1);
    c = signExtend(c, bits);
  }
  unsigned flags = goes_up && (def.flags & InBounds) ? def.flags : 0;
  if (is_ext)
    x = f.insert(op, ext.opc, ext.type, ext.flags, {x});
  base = f.insert(op, Opcode::GEP, def.type, flags, {base, x}, def.extra);
  return change(f, op, SplitOffset, Opcode::GEP, flags, {base, getInt(f, ext.type, c * def.extra)}, 1);
}

bool InstCombine::foldGEP(Func &f, OpId op) {
  const Op def = f[op];
  OpId base = f.operand(op, 0), index = f.operand(op, 1);
  if (f[index].opc != Opcode::ConstInt)
    return splitOffset(f, op);
  TypeId t = f[index].type;
  uint64_t offset = uint64_t(signExtend(f.constBits(index), m.types[t].bits)) * def.extra;
  if (m.types[t].bits != 64)
    return false;
  if (def.extra != 1)
    return change(f, op, ConstantScale, Opcode::GEP, def.flags, {base, getInt(f, t, offset)}, 1);
  const Op inner = f[base];
  if (inner.opc != Opcode::GEP || inner.extra != 1 || f[f.operand(base, 1)].opc != Opcode::ConstInt)
    return false;
  uint64_t first = f.constBits(f.operand(base, 1));
  return change(f, op, OffsetOfOffset, Opcode::GEP, mergeOffsetFlags(def.flags, inner.flags),
                {f.operand(base, 0), getInt(f, t, offset + first)}, 1);
}

// The predecessors compute the same op, and at most one of its operands differs.
bool InstCombine::foldPhi(Func &f, OpId op) {
  OpId first = f.operand(op, 0);
  const Op def = f[first];
  if (!(isBinary(def.opc) || isCast(def.opc) || def.opc == Opcode::ICmp || def.opc == Opcode::GEP))
    return false;
  OpId at = firstNonPhi(f, f[op].block);
  if (f[at].opc == Opcode::LandingPad)
    return false;
  uint32_t num = def.numOperands(), other = num;
  for (OpId v : f.operands(op)) {
    if (f[v].opc != def.opc || f[v].flags != def.flags || f[v].extra != def.extra || !f.hasOneUse(v))
      return false;
    for (uint32_t i = 0; i != num; ++i) {
      OpId x = f.operand(first, i), y = f.operand(v, i);
      if (x == y)
        continue;
      if ((other != num && other != i) || f[x].type != f[y].type || isConstant(f[x].opc) || isConstant(f[y].opc))
        return false;
      other = i;
    }
  }
  OpId operands[2] = {f.operand(first, 0), num == 2 ? f.operand(first, 1) : OpId::None};
  if (other != num) {
    OpId phi = f.insertPhi(op, f[operands[other]].type, 0, f[op].numOperands(), f.attachments[op].loc);
    for (uint32_t i = 0; i != f[op].numOperands(); ++i)
      f.initOperand(phi, i, f.operand(f.operand(op, i), other));
    operands[other] = phi;
  }
  OpId new_op = f.create(def.opc, def.type, def.flags, {operands, num}, def.extra);
  uint32_t loc = f.attachments[first].loc;
  for (OpId v : f.operands(op).subspan(1))
    loc = f.mergeLocs(loc, f.attachments[v].loc);
  f.attachments[new_op].loc = loc;
  f.insertBefore(at, new_op);
  f.moveRecordsBehind(new_op);
  return replace(f, op, SinkBelowPhi, new_op);
}

bool InstCombine::foldPow(Func &f, OpId op) {
  OpId x = f.operand(op, 0), y = f.operand(op, 1);
  auto is_const = [&](OpId v, double c) {
    return f[v].opc == Opcode::ConstFP && std::bit_cast<double>(f.constBits(v)) == c;
  };
  // x * x does not set errno.
  if (is_const(y, 2) && !m.calls[f[op].extra].writes) {
    f.attachments[op].meta = 0;
    return change(f, op, Power, Opcode::FMul, 0, {x, x});
  }
  if (!is_const(x, 1) && !is_const(y, 0) && !is_const(y, 1))
    return false;
  return replace(f, op, Power,
                 is_const(y, 0) ? f.getConst(Opcode::ConstFP, f[op].type, std::bit_cast<uint64_t>(1.0)) : x);
}

// strcmp(x, "") -> x[0], and strcmp("", x) -> -x[0]. strncmp may read no byte.
bool InstCombine::foldStrcmp(Func &f, OpId op) {
  for (uint32_t i = 0; i != 2; ++i) {
    OpId empty = f.operand(op, i), other = f.operand(op, !i);
    if (stringLength(f, m, empty) != 0)
      continue;
    OpId byte = f.insert(op, Opcode::Load, m.getIntType(8), 0, {other});
    if (i)
      return change(f, op, CompareEmpty, Opcode::ZExt, 0, {byte});
    byte = f.insert(op, Opcode::ZExt, f[op].type, 0, {byte});
    return change(f, op, CompareEmpty, Opcode::Sub, NSW, {getInt(f, f[op].type, 0), byte});
  }
  return false;
}

bool InstCombine::foldCall(Func &f, OpId op) {
  const CallInfo info = m.calls[f[op].extra];
  if (info.kind == Intrinsic::Pow)
    return foldPow(f, op);
  if (info.kind == Intrinsic::Strcmp)
    return foldStrcmp(f, op);
  if (!isMemIntrinsic(info.kind))
    return false;
  OpId length = f.operand(op, 2), is_volatile = f.operand(op, 3);
  if (f[length].opc != Opcode::ConstInt || f.constBits(is_volatile))
    return false;
  uint64_t size = f.constBits(length);
  OpId dst = f.operand(op, 0), src = f.operand(op, 1);
  if (!size) {
    ++stats.folds[EmptyCopy];
    remove(f, op);
    return true;
  }
  if (info.kind == Intrinsic::Memset || size > 8 || !std::has_single_bit(size))
    return false;
  OpId value = f.insert(op, Opcode::Load, m.getIntType(size * 8), info.src_align, {src});
  return change(f, op, SmallCopy, Opcode::Store, info.dst_align, {value, dst});
}

bool InstCombine::foldBranch(Func &f, OpId op) {
  OpId x = matchNot(f, m, f.operand(op, 0));
  // change() drops metadata, such as !unpredictable.
  if (x == OpId::None || f.attachments[op].meta)
    return false;
  const uint32_t swapped[] = {1, 0};
  f.keepSuccs(f[op].block, swapped);
  return change(f, op, BranchNot, Opcode::CondBr, 0, {x}, invertProbability(f[op].extra));
}

static bool isFreezePoison(const Func &f, OpId v) {
  return f[v].opc == Opcode::Freeze && f[f.operand(v, 0)].opc == Opcode::ConstPoison;
}

// Returns whether `store` writes to bytes of a slot that nothing else writes, except stores of `freeze poison`.
bool InstCombine::isOnlyWrite(const Func &f, OpId store) const {
  struct Address {
    OpId ptr;
    int64_t offset;
  };
  auto add_offset = [&](OpId gep, int64_t &offset) {
    const OpId index = f.operand(gep, 1);
    int64_t n;
    return f[index].opc == Opcode::ConstInt &&
           !__builtin_mul_overflow(int64_t(f.constBits(index)), int64_t(f[gep].extra), &n) &&
           !__builtin_add_overflow(offset, n, &offset);
  };
  OpId slot = f.operand(store, 1);
  int64_t begin = 0;
  for (; f[slot].opc == Opcode::GEP; slot = f.operand(slot, 0))
    if (!add_offset(slot, begin))
      return false;
  if (f[slot].opc != Opcode::Alloca)
    return false;
  const int64_t size = m.types[f[f.operand(store, 0)].type].accessSize();
  auto overlaps = [&](int64_t offset, uint64_t n) {
    return __int128(offset) < __int128(begin) + size && begin < __int128(offset) + n;
  };

  Vec<Address> worklist;
  worklist.push(temp, {slot, 0});
  uint32_t budget = max_slot_uses;
  while (!worklist.empty()) {
    const Address a = worklist.pop();
    for (UseRef u : f.uses(a.ptr)) {
      if (!budget--)
        return false;
      const Op &def = f[u.user];
      if (def.opc == Opcode::Load)
        continue;
      if (def.opc == Opcode::GEP) {
        Address next{u.user, a.offset};
        if (!add_offset(u.user, next.offset))
          return false;
        worklist.push(temp, next);
      } else if (def.opc == Opcode::Store && u.n) {
        const OpId value = f.operand(u.user, 0);
        if (!isFreezePoison(f, value) && overlaps(a.offset, m.types[f[value].type].accessSize()))
          return false;
      } else if (isCall(def.opc)) {
        const CallInfo &info = m.calls[def.extra];
        if (isLifetimeMarker(info.kind) || (isMemIntrinsic(info.kind) && u.n == 1))
          continue;
        if (isMemIntrinsic(info.kind)) {
          const OpId length = f.operand(u.user, 2);
          if (f[length].opc != Opcode::ConstInt || overlaps(a.offset, f.constBits(length)))
            return false;
        } else if (info.mayCapture(u.n) || info.mayWriteThrough(u.n)) {
          return false;
        }
      } else {
        return false;
      }
    }
  }
  return true;
}

// Removes the stores of `freeze`, a `freeze poison`, that leave other arbitrary bits in a slot, such as those of a copy
// of padding. Elsewhere the old bytes may be poison.
bool InstCombine::removeStoresOf(Func &f, OpId freeze) {
  Vec<OpId> stores;
  for (UseRef u : f.uses(freeze))
    if (f[u.user].opc == Opcode::Store && !u.n && !(f[u.user].flags & Volatile) && isOnlyWrite(f, u.user))
      stores.push(temp, u.user);
  for (OpId op : stores) {
    ++stats.folds[StoreUninitialized];
    remove(f, op);
  }
  return !stores.empty();
}

// Returns whether `op` is another op now, or is gone.
bool InstCombine::fold(Func &f, OpId op) {
  Opcode opc = f[op].opc;
  if (isBinary(opc))
    return foldBinary(f, op);
  if (isCast(opc))
    return foldCast(f, op);
  switch (opc) {
  case Opcode::Phi:
    return foldPhi(f, op);
  case Opcode::ICmp:
    return foldICmp(f, op);
  case Opcode::Select:
    return foldSelect(f, op);
  case Opcode::SMin:
  case Opcode::SMax:
  case Opcode::UMin:
  case Opcode::UMax:
    return foldMinMax(f, op);
  case Opcode::GEP:
    return foldGEP(f, op);
  case Opcode::Call:
    return foldCall(f, op);
  case Opcode::CondBr:
    return foldBranch(f, op);
  case Opcode::Load:
    if (OpId v = speculation.run(f, op); v != OpId::None)
      return replace(f, op, LoadOfSelect, v);
    return false;
  case Opcode::Store:
    if (f[f.operand(op, 0)].opc != Opcode::ConstPoison || (f[op].flags & Volatile))
      return false;
    ++stats.folds[StorePoison];
    remove(f, op);
    return true;
  default:
    return false;
  }
}

bool InstCombine::visit(Func &f, OpId op) {
  bool changed = false;
  while (f[op].opc != Opcode::Dead) {
    if (!f.hasUses(op) && f[op].opc != Opcode::Phi && isRemovable(m, f[op])) {
      eraseIfDead(f, op);
      return true;
    }
    // Before simplify() makes it 0.
    if (isFreezePoison(f, op) && removeStoresOf(f, op)) {
      changed = true;
      continue;
    }
    if (OpId v = simplify(f, m, op); v != OpId::None)
      return replace(f, op, Simplify, v);
    if (!fold(f, op))
      break;
    changed = true;
  }
  return changed;
}

bool InstCombine::run(Func &f) {
  dt.require(f);
  bool changed = false;
  for (BlockId b : dt.rpo)
    for (OpId op : f.ops(b)) {
      changed |= visit(f, op);
    }
  if (changed)
    f.removeDead(m);
  return changed;
}
} // namespace miniopt
