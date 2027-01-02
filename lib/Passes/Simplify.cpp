//===- Simplify.cpp - Folds that create no instruction --------------------===//
#include "Passes/Simplify.h"
#include <algorithm>
#include <bit>
#include <cmath>

namespace miniopt {
bool evaluate(Pred p, uint64_t a, uint64_t b, unsigned bits) {
  if (isSigned(p)) {
    uint64_t sign = 1ull << (bits - 1);
    a ^= sign;
    b ^= sign;
  }
  switch (toUnsigned(p)) {
  case Pred::EQ:
    return a == b;
  case Pred::NE:
    return a != b;
  case Pred::UGT:
    return a > b;
  case Pred::UGE:
    return a >= b;
  case Pred::ULT:
    return a < b;
  default:
    return a <= b;
  }
}

// Sets of the outcomes of a comparison, with the bits of LLVM's predicates of FCmp.
enum : unsigned { Equal = 1, Greater = 2, Less = 4, Unordered = 8 };

// The outcomes for which `def`, an ICmp or FCmp, is true.
static unsigned outcomesOf(const Op &def) {
  if (def.opc == Opcode::FCmp)
    return def.flags >> PredShift & 15;
  switch (toUnsigned(getPred(def))) {
  case Pred::EQ:
    return Equal;
  case Pred::NE:
    return Greater | Less;
  case Pred::UGT:
    return Greater;
  case Pred::UGE:
    return Greater | Equal;
  case Pred::ULT:
    return Less;
  default:
    return Less | Equal;
  }
}

int isImplied(const Func &f, OpId b, OpId a, bool is_true) {
  const Op &da = f[a], &db = f[b];
  if (da.opc != db.opc || (da.opc != Opcode::ICmp && da.opc != Opcode::FCmp))
    return -1;
  const bool is_swapped = f.operand(a, 0) != f.operand(b, 0);
  if (f.operand(a, 0) != f.operand(b, is_swapped) || f.operand(a, 1) != f.operand(b, !is_swapped))
    return -1;
  // Less is another outcome for signed operands.
  if (da.opc == Opcode::ICmp && !isEquality(getPred(da)) && !isEquality(getPred(db)) &&
      isSigned(getPred(da)) != isSigned(getPred(db)))
    return -1;
  unsigned possible = outcomesOf(da), holds = outcomesOf(db);
  if (!is_true)
    possible ^= Equal | Greater | Less | (da.opc == Opcode::FCmp ? Unordered : 0);
  if (is_swapped)
    holds = (holds & (Equal | Unordered)) | (holds & Greater ? Less : 0) | (holds & Less ? Greater : 0);
  holds &= possible;
  return !holds ? 0 : holds == possible ? 1 : -1;
}

namespace {
struct Simplifier {
  Func &f;
  const ModuleInfo &m;

  bool isInt(OpId v) const { return f[v].opc == Opcode::ConstInt; }
  bool isInteger(OpId v) const { return m.types[f[v].type].kind == TypeKind::Int; }
  OpId getInt(TypeId t, uint64_t v) { return f.getConst(Opcode::ConstInt, t, v & lowBits(m.types[t].bits)); }
  OpId poison(TypeId t) { return f.getConst(Opcode::ConstPoison, t, 0); }

  OpId foldBinary(Opcode opc, TypeId t, uint64_t a, uint64_t b);
  OpId simplifyBinary(OpId op);
  OpId simplifyLogic(bool is_and, OpId a, OpId b);
  OpId simplifyCast(OpId op);
  uint64_t takeOffset(OpId &ptr);
  uint64_t objectSize(OpId v) const;
  OpId compareOffsets(TypeId t, Pred p, OpId x, OpId y);
  // The attribute is for those that simplify() calls most often. Otherwise clang stops inlining them as it grows.
  [[gnu::always_inline]] OpId simplifyICmp(OpId op);
  OpId simplifySelect(OpId op);
  OpId simplifyMinMax(OpId op);
  OpId simplifyFloat(OpId op);
  OpId simplifyFCmp(OpId op);
  [[gnu::always_inline]] OpId simplifyGEP(OpId op);
  OpId simplifyExtractElement(OpId op);
  OpId simplifyExtractValue(OpId op);
  OpId simplifyOverflow(OpId op);
  [[gnu::always_inline]] OpId simplifyPhi(OpId op);
  [[gnu::always_inline]] OpId simplifyLoad(OpId op);
  OpId simplifyBits(OpId op);
  OpId simplifyCall(OpId op);
  std::span<const uint8_t> getData(OpId ptr) const { return constantData(f, m, ptr); }

  double getFloat(OpId v) const {
    uint64_t bits = f.constBits(v);
    return m.types[f[v].type].bits == 32 ? std::bit_cast<float>(uint32_t(bits)) : std::bit_cast<double>(bits);
  }
  // Classifies `v` as a value of `t`.
  int classify(TypeId t, double v) const {
    return m.types[t].bits == 32 ? std::fpclassify(float(v)) : std::fpclassify(v);
  }
  // None for a NaN, whose bits are not fixed, and for a denormal, which the
  // mode of the function may flush.
  OpId getFloatConst(TypeId t, double v) {
    bool is_float = m.types[t].bits == 32;
    int fp_class = classify(t, v);
    if (fp_class == FP_NAN || fp_class == FP_SUBNORMAL)
      return OpId::None;
    return f.getConst(Opcode::ConstFP, t, is_float ? std::bit_cast<uint32_t>(float(v)) : std::bit_cast<uint64_t>(v));
  }
};
} // namespace

OpId Simplifier::foldBinary(Opcode opc, TypeId t, uint64_t a, uint64_t b) {
  unsigned bits = m.types[t].bits;
  int64_t sa = signExtend(a, bits), sb = signExtend(b, bits);
  // Wrapping with a flag gives poison; the wrapped result is one choice of it.
  switch (opc) {
  case Opcode::Add:
    return getInt(t, a + b);
  case Opcode::Sub:
    return getInt(t, a - b);
  case Opcode::Mul:
    return getInt(t, a * b);
  case Opcode::And:
    return getInt(t, a & b);
  case Opcode::Or:
    return getInt(t, a | b);
  case Opcode::Xor:
    return getInt(t, a ^ b);
  case Opcode::UDiv:
    return b ? getInt(t, a / b) : OpId::None;
  case Opcode::URem:
    return b ? getInt(t, a % b) : OpId::None;
  case Opcode::SDiv:
  case Opcode::SRem:
    if (!b || sb == -1)
      return OpId::None;
    return getInt(t, opc == Opcode::SDiv ? sa / sb : sa % sb);
  case Opcode::Shl:
    return b < bits ? getInt(t, a << b) : poison(t);
  case Opcode::LShr:
    return b < bits ? getInt(t, a >> b) : poison(t);
  case Opcode::AShr:
    return b < bits ? getInt(t, sa >> b) : poison(t);
  default:
    return OpId::None;
  }
}

// a && b or a || b, where b need not be evaluated if a decides.
OpId Simplifier::simplifyLogic(bool is_and, OpId a, OpId b) {
  const int r = f[a].opc == f[b].opc && isInteger(a) ? isImplied(f, b, a, is_and) : -1;
  // x < y && x <= y => x < y, x < y && x > y => false
  return r < 0 ? OpId::None : r == is_and ? a : getInt(f[a].type, r);
}

OpId Simplifier::simplifyBinary(OpId op) {
  const Op def = f[op];
  TypeId t = def.type;
  if (m.types[t].kind == TypeKind::Float)
    return simplifyFloat(op);
  if (m.types[t].kind != TypeKind::Int)
    return OpId::None;
  OpId x = f.operand(op, 0), y = f.operand(op, 1);
  if (isInt(x) && isInt(y))
    return foldBinary(def.opc, t, f.constBits(x), f.constBits(y));
  if (isCommutative(def.opc) && isInt(x))
    std::swap(x, y);
  uint64_t ones = lowBits(m.types[t].bits);
  if (isInt(y)) {
    uint64_t c = f.constBits(y);
    switch (def.opc) {
    case Opcode::Add:
    case Opcode::Sub:
    case Opcode::Shl:
    case Opcode::LShr:
    case Opcode::AShr:
    case Opcode::Xor:
      if (!c)
        return x;
      break;
    case Opcode::Or:
      if (!c || c == ones)
        return c ? y : x;
      break;
    case Opcode::And:
      if (!c || c == ones)
        return c ? x : y;
      // The mask keeps all bits that an extension left.
      if (f[x].opc == Opcode::ZExt && isInteger(f.operand(x, 0))) {
        uint64_t kept = lowBits(m.types[f[f.operand(x, 0)].type].bits);
        if ((c & kept) == kept)
          return x;
      }
      break;
    case Opcode::Mul:
      if (c <= 1)
        return c ? x : y;
      break;
    case Opcode::UDiv:
    case Opcode::SDiv:
      if (c == 1)
        return x;
      break;
    case Opcode::URem:
    case Opcode::SRem:
      if (c == 1)
        return getInt(t, 0);
      break;
    default:
      break;
    }
  } else if (isInt(x) && !f.constBits(x)) {
    // 0 divided or shifted.
    if (def.opc >= Opcode::UDiv && def.opc <= Opcode::AShr)
      return x;
  } else if (def.opc == Opcode::AShr && isInt(x) && f.constBits(x) == ones) {
    return x;
  }
  if (x == y)
    switch (def.opc) {
    case Opcode::And:
    case Opcode::Or:
      return x;
    case Opcode::Xor:
    case Opcode::Sub:
    case Opcode::URem:
    case Opcode::SRem:
      return getInt(t, 0);
    case Opcode::UDiv:
    case Opcode::SDiv:
      return getInt(t, 1);
    default:
      break;
    }
  // X & (X | Y), X | (X & Y).
  if (def.opc == Opcode::And || def.opc == Opcode::Or) {
    const Opcode dual = def.opc == Opcode::And ? Opcode::Or : Opcode::And;
    auto absorbs = [&](OpId a, OpId b) { return f[b].opc == dual && (f.operand(b, 0) == a || f.operand(b, 1) == a); };
    if (absorbs(x, y))
      return x;
    if (absorbs(y, x))
      return y;
    if (m.types[t].bits != 1)
      return OpId::None;
    if (OpId r = simplifyLogic(def.opc == Opcode::And, x, y); r != OpId::None)
      return r;
    return simplifyLogic(def.opc == Opcode::And, y, x);
  }
  // (a - b) + b, (a + b) - b, (a ^ b) ^ b.
  auto other = [&](OpId v, Opcode opc, OpId known) {
    if (f[v].opc != opc)
      return OpId::None;
    if (f.operand(v, 1) == known)
      return f.operand(v, 0);
    return opc != Opcode::Sub && f.operand(v, 0) == known ? f.operand(v, 1) : OpId::None;
  };
  if (def.opc == Opcode::Add) {
    if (OpId r = other(x, Opcode::Sub, y); r != OpId::None)
      return r;
    return other(y, Opcode::Sub, x);
  }
  if (def.opc == Opcode::Sub)
    return other(x, Opcode::Add, y);
  if (def.opc == Opcode::Xor) {
    if (OpId r = other(x, Opcode::Xor, y); r != OpId::None)
      return r;
    return other(y, Opcode::Xor, x);
  }
  return OpId::None;
}

OpId Simplifier::simplifyCast(OpId op) {
  const Op def = f[op];
  OpId x = f.operand(op, 0);
  TypeId t = def.type, from = f[x].type;
  const TypeInfo &to = m.types[t];
  if (isInt(x) && to.kind == TypeKind::Int) {
    uint64_t c = f.constBits(x);
    if (def.opc == Opcode::SExt)
      c = signExtend(c, m.types[from].bits);
    return getInt(t, c);
  }
  if (def.opc == Opcode::BitCast) {
    if (t == from)
      return x;
    if (isInt(x) && to.kind == TypeKind::Float)
      return f.getConst(Opcode::ConstFP, t, f.constBits(x));
    if (f[x].opc == Opcode::ConstFP && to.kind == TypeKind::Int)
      return f.getConst(Opcode::ConstInt, t, f.constBits(x));
  }
  if (f[x].opc == Opcode::ConstFP && to.kind == TypeKind::Float &&
      (def.opc == Opcode::FPExt || def.opc == Opcode::FPTrunc))
    return classify(from, getFloat(x)) == FP_SUBNORMAL ? OpId::None : getFloatConst(t, getFloat(x));
  if (isInt(x) && to.kind == TypeKind::Float) {
    // Only values that a double holds, so that one rounding is left.
    int64_t c = def.opc == Opcode::SIToFP ? signExtend(f.constBits(x), m.types[from].bits) : int64_t(f.constBits(x));
    int64_t min = def.opc == Opcode::SIToFP ? -(1ll << 53) : 0;
    if ((def.opc == Opcode::SIToFP || def.opc == Opcode::UIToFP) && c >= min && c <= 1ll << 53)
      return getFloatConst(t, double(c));
  }
  // ptrtoint (inttoptr y). The other direction would change the provenance.
  if (def.opc == Opcode::PtrToInt && f[x].opc == Opcode::IntToPtr && f[f.operand(x, 0)].type == t &&
      to.bits == m.types[from].bits)
    return f.operand(x, 0);
  // trunc (ext y) back to the type of y.
  if (def.opc == Opcode::Trunc && (f[x].opc == Opcode::ZExt || f[x].opc == Opcode::SExt) &&
      f[f.operand(x, 0)].type == t)
    return f.operand(x, 0);
  return OpId::None;
}

// Replaces `ptr` by its base if a constant is added to it, and returns that.
uint64_t Simplifier::takeOffset(OpId &ptr) {
  uint64_t offset = 0;
  if (f[ptr].opc == Opcode::GEP && f[f.operand(ptr, 1)].opc == Opcode::ConstInt) {
    OpId index = f.operand(ptr, 1);
    offset = uint64_t(signExtend(f.constBits(index), m.types[f[index].type].bits)) * f[ptr].extra;
    ptr = f.operand(ptr, 0);
  }
  if (f[ptr].opc == Opcode::ConstSymbol) {
    offset += f.symbolOffset(ptr);
    ptr = f.getConst(Opcode::ConstSymbol, f[ptr].type, f.constBits(ptr) >> 32 << 32);
  }
  return offset;
}

// The size of a slot, a variable or what an argument points to, or 0 if it is
// not known.
uint64_t Simplifier::objectSize(OpId v) const {
  const Op &def = f[v];
  if (def.opc == Opcode::Alloca)
    return def.numOperands() ? 0 : m.types[TypeId(def.extra)].size;
  if (def.opc == Opcode::Arg)
    return f.dereferenceable(v);
  return def.opc == Opcode::ConstSymbol ? m.symbols[def.extra].size : 0;
}

// Orders two addresses in one object.
OpId Simplifier::compareOffsets(TypeId t, Pred p, OpId x, OpId y) {
  // Without inbounds, the addition may wrap.
  auto is_inbounds = [&](OpId v) { return f[v].opc != Opcode::GEP || f[v].flags & InBounds; };
  const bool are_inbounds = is_inbounds(x) && is_inbounds(y);
  const uint64_t c1 = takeOffset(x), c2 = takeOffset(y);
  if (x != y || isSigned(p))
    return OpId::None;
  // The offsets of a constant have no flag.
  if (f[x].opc == Opcode::ConstSymbol ? std::max(c1, c2) > objectSize(x) : !are_inbounds)
    return OpId::None;
  // An offset may be negative.
  constexpr uint64_t sign = 1ull << 63;
  return getInt(t, evaluate(p, c1 ^ sign, c2 ^ sign, 64));
}

uint64_t possibleBits(const Func &f, const ModuleInfo &m, OpId v, unsigned depth) {
  auto is_int = [&](OpId x) { return m.types[f[x].type].kind == TypeKind::Int; };
  auto width = [&](OpId x) { return m.types[f[x].type].bits; };
  const Op &def = f[v];
  const unsigned bits = width(v);
  const uint64_t all = lowBits(bits);
  if (def.opc == Opcode::ConstInt)
    return f.constBits(v);
  if (depth == max_depth)
    return all;
  auto of_operand = [&](uint32_t i) { return possibleBits(f, m, f.operand(v, i), depth + 1); };
  auto shift = [&]() -> uint64_t {
    OpId by = f.operand(v, 1);
    return f[by].opc == Opcode::ConstInt && f.constBits(by) < bits ? f.constBits(by) : ~0ull;
  };
  switch (def.opc) {
  case Opcode::ZExt:
    return is_int(f.operand(v, 0)) ? of_operand(0) : all;
  case Opcode::SExt:
    return is_int(f.operand(v, 0)) ? signExtend(of_operand(0), width(f.operand(v, 0))) & all : all;
  case Opcode::Trunc:
    return is_int(f.operand(v, 0)) ? of_operand(0) & all : all;
  case Opcode::And: {
    uint64_t y = of_operand(1);
    return y ? of_operand(0) & y : 0;
  }
  case Opcode::Or:
  case Opcode::Xor:
    return of_operand(0) | of_operand(1);
  case Opcode::Select:
    return of_operand(1) | of_operand(2);
  case Opcode::SMin:
  case Opcode::SMax:
  case Opcode::UMax:
    return of_operand(0) | of_operand(1);
  case Opcode::UMin: {
    const uint64_t x = of_operand(0), y = of_operand(1);
    return (x | y) & lowBits(std::min(std::bit_width(x), std::bit_width(y)));
  }
  case Opcode::Add: {
    uint64_t x = of_operand(0), y = of_operand(1), either = x | y;
    // One more bit for the carry.
    return x & y ? lowBits(std::min<unsigned>(bits, std::bit_width(either) + 1)) & -(either & -either) : either;
  }
  case Opcode::Mul: {
    uint64_t x = of_operand(0), y = of_operand(1);
    return lowBits(std::min<unsigned>(bits, std::bit_width(x) + std::bit_width(y))) &
           -((x & -x) << std::countr_zero(y | 1ull << 63));
  }
  case Opcode::UDiv:
    return lowBits(std::bit_width(of_operand(0)));
  case Opcode::URem:
    return lowBits(std::min(std::bit_width(of_operand(0)), std::bit_width(of_operand(1))));
  case Opcode::Shl:
    if (uint64_t c = shift(); c != ~0ull)
      return of_operand(0) << c & all;
    return all;
  case Opcode::LShr:
    if (uint64_t c = shift(); c != ~0ull)
      return of_operand(0) >> c;
    return all;
  case Opcode::AShr:
    if (uint64_t c = shift(); c != ~0ull)
      return uint64_t(signExtend(of_operand(0), bits) >> c) & all;
    return all;
  case Opcode::Call: {
    // No object is larger than half of the address space.
    const Intrinsic kind = m.calls[def.extra].kind;
    return kind == Intrinsic::Strlen || kind == Intrinsic::Strnlen ? all >> 1 : all;
  }
  default:
    return all;
  }
}

OpId Simplifier::simplifyICmp(OpId op) {
  const Op def = f[op];
  Pred p = getPred(def);
  OpId x = f.operand(op, 0), y = f.operand(op, 1);
  TypeId t = def.type;
  const TypeInfo &compared = m.types[f[x].type];
  if (m.types[t].kind != TypeKind::Int)
    return OpId::None;
  if (x == y)
    return getInt(t, evaluate(p, 0, 0, 1));
  if (compared.kind != TypeKind::Int) {
    // null or inttoptr C
    auto get_address = [&](OpId v) -> std::optional<uint64_t> {
      if (f[v].opc == Opcode::ConstNull)
        return 0;
      if (f[v].opc == Opcode::IntToPtr && isInt(f.operand(v, 0)))
        return f.constBits(f.operand(v, 0)) & lowBits(compared.bits);
      return std::nullopt;
    };
    if (compared.kind == TypeKind::Ptr)
      if (const auto a = get_address(x), b = get_address(y); a && b)
        return getInt(t, evaluate(p, *a, *b, compared.bits));
    if (compared.kind != TypeKind::Ptr)
      return OpId::None;
    if (!isEquality(p))
      return compareOffsets(t, p, x, y);
    // The address of an object is not null.
    if (f[x].opc == Opcode::ConstNull)
      std::swap(x, y);
    if (f[y].opc == Opcode::ConstNull &&
        (f[x].opc == Opcode::Alloca || (f[x].opc == Opcode::Arg && f.dereferenceable(x) && !f.is_null_valid) ||
         (f[x].opc == Opcode::ConstSymbol && !f.symbolOffset(x) && m.symbols[f[x].extra].is_non_null)))
      return getInt(t, p == Pred::NE);
    // X + C1 == X + C2.
    uint64_t c1 = takeOffset(x), c2 = takeOffset(y);
    if (x == y)
      return getInt(t, evaluate(p, c1, c2, 64));
    // A slot and another object do not overlap, so neither starts in the other.
    const uint64_t x_size = objectSize(x), y_size = objectSize(y);
    if ((f[x].opc == Opcode::Alloca || f[y].opc == Opcode::Alloca) && x_size && y_size &&
        (c1 - c2 < x_size || c2 - c1 < y_size))
      return getInt(t, p == Pred::NE);
    return OpId::None;
  }
  unsigned bits = compared.bits;
  if (isInt(x)) {
    std::swap(x, y);
    p = swapPred(p);
  }
  if (!isInt(y))
    return OpId::None;
  uint64_t c = f.constBits(y);
  if (isInt(x))
    return getInt(t, evaluate(p, f.constBits(x), c, bits));
  // All values or none.
  if (!ValueRange(p, c, bits).size)
    return getInt(t, evaluate(p, 0, c, bits));
  const uint64_t possible = possibleBits(f, m, x);
  if (isEquality(p))
    return c & ~possible ? getInt(t, p == Pred::NE) : OpId::None;
  // The result for 0 and for the largest value is that for all between.
  if (const bool if_zero = evaluate(p, 0, c, bits);
      if_zero == evaluate(p, possible, c, bits) && !(isSigned(p) && possible >> (bits - 1) & 1))
    return getInt(t, if_zero);
  return OpId::None;
}

OpId Simplifier::simplifyFloat(OpId op) {
  Opcode opc = f[op].opc;
  TypeId t = f[op].type;
  OpId x = f.operand(op, 0), y = f.operand(op, 1);
  if (f[y].opc != Opcode::ConstFP)
    return OpId::None;
  double b = getFloat(y);
  if (f[x].opc != Opcode::ConstFP) {
    if ((opc == Opcode::FMul || opc == Opcode::FDiv) && b == 1)
      return x;
    // x + 0.0 changes -0.0.
    if (b == 0 && ((opc == Opcode::FAdd && std::signbit(b)) || (opc == Opcode::FSub && !std::signbit(b))))
      return x;
    return OpId::None;
  }
  double a = getFloat(x);
  if (classify(f[x].type, a) == FP_SUBNORMAL || classify(f[x].type, b) == FP_SUBNORMAL)
    return OpId::None;
  // For float operands, rounding the double result again gives the same.
  switch (opc) {
  case Opcode::FAdd:
    return getFloatConst(t, a + b);
  case Opcode::FSub:
    return getFloatConst(t, a - b);
  case Opcode::FMul:
    return getFloatConst(t, a * b);
  case Opcode::FDiv:
    return b == 0 ? OpId::None : getFloatConst(t, a / b);
  default:
    return OpId::None;
  }
}

OpId Simplifier::simplifyFCmp(OpId op) {
  OpId x = f.operand(op, 0), y = f.operand(op, 1);
  const bool is_x_const = f[x].opc == Opcode::ConstFP, is_y_const = f[y].opc == Opcode::ConstFP;
  if (!(is_x_const || is_y_const) || m.types[f[op].type].kind != TypeKind::Int)
    return OpId::None;
  unsigned possible = Equal | Greater | Less | Unordered;
  const double a = is_x_const ? getFloat(x) : 0, b = is_y_const ? getFloat(y) : 0;
  if (std::isunordered(a, b)) {
    possible = Unordered;
  } else if (is_x_const && is_y_const) {
    if (classify(f[x].type, a) == FP_SUBNORMAL || classify(f[x].type, b) == FP_SUBNORMAL)
      return OpId::None;
    possible = a == b ? Equal : a > b ? Greater : Less;
  } else if (std::isinf(a) || std::isinf(b)) {
    // Nothing is greater than +inf or less than -inf.
    possible &= a > b ? ~Less : ~Greater;
  } else if (const Op &v = f[is_x_const ? y : x];
             a == 0 && b == 0 && v.opc == Opcode::Call && m.calls[v.extra].kind == Intrinsic::FAbs) {
    possible &= is_x_const ? ~Greater : ~Less;
  }
  const unsigned holds = outcomesOf(f[op]) & possible;
  return !holds ? getInt(f[op].type, 0) : holds == possible ? getInt(f[op].type, 1) : OpId::None;
}

OpId Simplifier::simplifyGEP(OpId op) {
  OpId ptr = f.operand(op, 0);
  const Op def = f[op], base = f[ptr];
  if (!isInt(f.operand(op, 1)))
    return OpId::None;
  uint64_t c = f.constBits(f.operand(op, 1));
  if (!c)
    return ptr;
  if (base.opc != Opcode::ConstSymbol)
    return OpId::None;
  int64_t offset = f.symbolOffset(ptr) + c * def.extra;
  if (offset != int32_t(offset))
    return OpId::None;
  return f.getConst(Opcode::ConstSymbol, def.type, uint64_t(base.extra) << 32 | uint32_t(offset),
                    !offset               ? 0u
                    : f.symbolOffset(ptr) ? mergeOffsetFlags(base.flags, def.flags)
                                          : unsigned(def.flags));
}

// The value that was inserted there last.
OpId Simplifier::simplifyExtractElement(OpId op) {
  OpId v = f.operand(op, 0), index = f.operand(op, 1);
  if (!isInt(index))
    return OpId::None;
  for (; f[v].opc == Opcode::InsertElement && isInt(f.operand(v, 2)); v = f.operand(v, 0))
    if (f.constBits(f.operand(v, 2)) == f.constBits(index))
      return f.operand(v, 1);
  return OpId::None;
}

// Extracts the result or the overflow bit of an intrinsic with two constants.
OpId Simplifier::simplifyOverflow(OpId op) {
  const OpId call = f.operand(op, 0);
  const Intrinsic kind = m.calls[f[call].extra].kind;
  if (kind < Intrinsic::SAddOverflow || kind > Intrinsic::UMulOverflow || !isInt(f.operand(call, 0)) ||
      !isInt(f.operand(call, 1)))
    return OpId::None;
  const bool is_signed =
      kind == Intrinsic::SAddOverflow || kind == Intrinsic::SSubOverflow || kind == Intrinsic::SMulOverflow;
  const unsigned bits = m.types[f[f.operand(call, 0)].type].bits;
  auto get = [&](uint32_t i) -> __int128 {
    const uint64_t c = f.constBits(f.operand(call, i));
    return is_signed ? __int128(signExtend(c, bits)) : __int128(c);
  };
  const __int128 a = get(0), b = get(1);
  // The product of two unsigned numbers of 64 bits needs all 128.
  const __int128 result = kind >= Intrinsic::SMulOverflow   ? __int128((unsigned __int128)a * (unsigned __int128)b)
                          : kind >= Intrinsic::SSubOverflow ? a - b
                                                            : a + b;
  const uint64_t low = uint64_t(result) & lowBits(bits);
  if (!f.words(op)[0])
    return getInt(f[op].type, low);
  return getInt(f[op].type, result != (is_signed ? __int128(signExtend(low, bits)) : __int128(low)));
}

OpId Simplifier::simplifyExtractValue(OpId op) {
  if (f[f.operand(op, 0)].opc == Opcode::Call)
    return simplifyOverflow(op);
  std::span<const uint32_t> wanted = f.words(op);
  for (OpId v = f.operand(op, 0); f[v].opc == Opcode::InsertValue; v = f.operand(v, 0)) {
    std::span<const uint32_t> inserted = f.words(v);
    auto [a, b] = std::ranges::mismatch(wanted, inserted);
    if (a == wanted.end() && b == inserted.end())
      return f.operand(v, 1);
    if (a == wanted.end() || b == inserted.end())
      return OpId::None; // One contains the other.
  }
  return OpId::None;
}

// All operands are the same value or the phi itself.
OpId Simplifier::simplifyPhi(OpId op) {
  OpId same = OpId::None;
  for (OpId v : f.operands(op))
    if (v != op && v != same) {
      if (same != OpId::None)
        return OpId::None;
      same = v;
    }
  return same;
}

OpId Simplifier::simplifySelect(OpId op) {
  OpId c = f.operand(op, 0), x = f.operand(op, 1), y = f.operand(op, 2);
  if (isInt(c))
    return f.constBits(c) ? x : y;
  if (x == y)
    return x;
  // select c, true, false
  if (isInt(x) && isInt(y) && f[op].type == f[c].type && f.constBits(x) && !f.constBits(y))
    return c;
  if (f[op].type == f[c].type && (isInt(x) || isInt(y))) {
    // select c, x, false is c && x, and select c, true, y is c || y.
    const bool is_and = isInt(y);
    if (f.constBits(is_and ? y : x) != is_and)
      if (OpId r = simplifyLogic(is_and, c, is_and ? x : y); r != OpId::None)
        return r;
  }
  // select (v == k), k, v -> v, and select (v == k), k op C, v op C -> v op C
  if (f[c].opc == Opcode::ICmp && isEquality(getPred(f[c]))) {
    const bool is_eq = getPred(f[c]) == Pred::EQ;
    const OpId v = f.operand(c, 0), k = f.operand(c, 1), other = is_eq ? y : x;
    OpId equal = is_eq ? x : y;
    if (equal == v)
      equal = k;
    if (other == v && equal == k && (isInt(k) || f[k].opc == Opcode::ConstNull))
      return other;
    const Op def = f[other];
    // Its flags must not make it poison if v is k.
    if (isInt(k) && isInt(equal) && isBinary(def.opc) && f.operand(other, 0) == v && isInt(f.operand(other, 1)) &&
        (!def.flags || (!f.constBits(k) && def.opc != Opcode::Sub)) &&
        foldBinary(def.opc, def.type, f.constBits(k), f.constBits(f.operand(other, 1))) == equal)
      return other;
  }
  return OpId::None;
}

OpId Simplifier::simplifyMinMax(OpId op) {
  const Opcode opc = f[op].opc;
  const bool is_signed = isSigned(predOf(opc)), is_min = opc == Opcode::SMin || opc == Opcode::UMin;
  // The same with the other direction: min and max.
  const Opcode other = Opcode(int(opc) + (is_min ? 1 : -1));
  OpId x = f.operand(op, 0), y = f.operand(op, 1);
  if (x == y)
    return x;
  for (uint32_t i = 0; i != 2; ++i, std::swap(x, y))
    if ((f[x].opc == opc || f[x].opc == other) && contains(f.operands(x), y))
      return f[x].opc == opc ? x : y; // min (min (a, b), b) => min (a, b), min (max (a, b), b) => b
  if (!isInteger(op))
    return OpId::None;
  if (isInt(x))
    std::swap(x, y);
  if (!isInt(y))
    return OpId::None;
  const unsigned bits = m.types[f[op].type].bits;
  const uint64_t c = f.constBits(y), mask = lowBits(bits);
  auto wins = [&](uint64_t a, uint64_t b) { return evaluate(predOf(opc), a, b, bits); };
  if (isInt(x))
    return wins(c, f.constBits(x)) ? y : x;
  // No number is less than the first, or greater than the last.
  const uint64_t least = is_signed ? 1ull << (bits - 1) : 0, greatest = ~least & mask;
  if (c == (is_min ? least : greatest))
    return y;
  if (c == (is_min ? greatest : least))
    return x;
  // min (min (a, c1), c2) => min (a, c1) if c1 <= c2, and max (min (a, c1), c2) => c2 if c1 <= c2
  if ((f[x].opc == opc || f[x].opc == other) && isInt(f.operand(x, 1))) {
    const uint64_t d = f.constBits(f.operand(x, 1));
    if (f[x].opc == opc ? !wins(c, d) : !wins(d, c))
      return f[x].opc == opc ? x : y;
  }
  // x is between 0 and `possible`.
  if (const uint64_t possible = possibleBits(f, m, x); !is_signed || !(possible >> (bits - 1) & 1)) {
    if (!wins(c, possible) && !wins(c, 0))
      return x;
    if (!wins(possible, c) && !wins(0, c))
      return y;
  }
  return OpId::None;
}

std::span<const uint8_t> constantData(const Func &f, const ModuleInfo &m, OpId ptr) {
  if (f[ptr].opc != Opcode::ConstSymbol)
    return {};
  const SymbolInfo &symbol = m.symbols[f[ptr].extra];
  uint64_t offset = f.symbolOffset(ptr);
  if (!symbol.data || offset >= symbol.size)
    return {};
  return {symbol.data + offset, symbol.size - offset};
}

std::optional<uint64_t> stringLength(const Func &f, const ModuleInfo &m, OpId ptr) {
  const std::span<const uint8_t> data = constantData(f, m, ptr);
  const auto nul = std::ranges::find(data, 0);
  return nul == data.end() ? std::nullopt : std::optional<uint64_t>(nul - data.begin());
}

OpId Simplifier::simplifyLoad(OpId op) {
  const TypeInfo &t = m.types[f[op].type];
  std::span<const uint8_t> data = getData(f.operand(op, 0));
  if (f[op].flags & Volatile || data.size() < t.size || t.bits != 8 * t.size || t.size > 8 ||
      (t.kind != TypeKind::Int && t.kind != TypeKind::Float))
    return OpId::None;
  uint64_t v = 0;
  for (uint32_t i = t.size; i--;)
    v = v << 8 | data[i];
  return f.getConst(t.kind == TypeKind::Int ? Opcode::ConstInt : Opcode::ConstFP, f[op].type, v);
}

// An intrinsic on the bits of constant integers.
OpId Simplifier::simplifyBits(OpId op) {
  const TypeId t = f[op].type;
  const OperandRange operands = f.operands(op);
  const unsigned bits = m.types[t].bits;
  if (!isInteger(op) || !isInt(operands[0]))
    return OpId::None;
  const uint64_t c = f.constBits(operands[0]);
  const Intrinsic kind = m.calls[f[op].extra].kind;
  switch (kind) {
  case Intrinsic::Abs:
    return getInt(t, signExtend(c, bits) < 0 ? -c : c);
  case Intrinsic::Ctlz:
    return getInt(t, bits - std::bit_width(c));
  case Intrinsic::Cttz:
    return getInt(t, c ? std::countr_zero(c) : bits);
  case Intrinsic::Ctpop:
    return getInt(t, std::popcount(c));
  case Intrinsic::Bswap:
    return getInt(t, __builtin_bswap64(c) >> (64 - bits));
  default: {
    // fshl: the high bits of a:b << n. fshr: the low bits of a:b >> n.
    if (!isInt(operands[1]) || !isInt(operands[2]))
      return OpId::None;
    unsigned n = f.constBits(operands[2]) % bits;
    if (kind == Intrinsic::Fshr)
      n = bits - n;
    const unsigned __int128 both = (unsigned __int128)c << bits | f.constBits(operands[1]);
    return getInt(t, uint64_t(both >> (bits - n)));
  }
  }
}

// Functions of the C library that read constant data, and llvm.is.constant, which llc takes for false if the argument
// never becomes a constant.
OpId Simplifier::simplifyCall(OpId op) {
  Intrinsic kind = m.calls[f[op].extra].kind;
  if (kind == Intrinsic::IsConstant) {
    const Opcode opc = f[f.operand(op, 0)].opc;
    return isConstant(opc) && opc <= Opcode::ConstNull ? getInt(f[op].type, 1) : OpId::None;
  }
  if (kind >= Intrinsic::Abs && kind <= Intrinsic::Fshr)
    return simplifyBits(op);
  if (kind == Intrinsic::Strlen) {
    const std::optional<uint64_t> length = stringLength(f, m, f.operand(op, 0));
    return length ? getInt(f[op].type, *length) : OpId::None;
  }
  if (kind != Intrinsic::Strcmp && kind != Intrinsic::Strncmp && kind != Intrinsic::Memcmp)
    return OpId::None;
  uint64_t size = ~0ull;
  if (kind != Intrinsic::Strcmp) {
    if (!isInt(f.operand(op, 2)))
      return OpId::None;
    size = f.constBits(f.operand(op, 2));
  }
  if (f.operand(op, 0) == f.operand(op, 1))
    return getInt(f[op].type, 0);
  std::span<const uint8_t> a = getData(f.operand(op, 0)), b = getData(f.operand(op, 1));
  for (uint64_t i = 0; i != size; ++i) {
    if (i >= a.size() || i >= b.size())
      return OpId::None;
    if (a[i] != b[i])
      return getInt(f[op].type, a[i] < b[i] ? -1 : 1);
    if (!a[i] && kind != Intrinsic::Memcmp)
      break;
  }
  return getInt(f[op].type, 0);
}

// Returns whether `v` is known not to be poison.
static bool isNeverPoison(const Func &f, const ModuleInfo &m, OpId v, unsigned depth = 0) {
  const Op &def = f[v];
  if (isConstant(def.opc))
    return def.opc <= Opcode::ConstNull;
  if (def.opc == Opcode::Freeze)
    return true;
  auto is_known = [&](unsigned i) { return isNeverPoison(f, m, f.operand(v, i), depth + 1); };
  if (depth == 6)
    return false;
  switch (def.opc) {
  case Opcode::Shl:
  case Opcode::LShr:
  case Opcode::AShr:
    if (f[f.operand(v, 1)].opc != Opcode::ConstInt || f.constBits(f.operand(v, 1)) >= m.types[def.type].bits)
      return false;
    [[fallthrough]];
  case Opcode::Add:
  case Opcode::Sub:
  case Opcode::Mul:
  case Opcode::And:
  case Opcode::Or:
  case Opcode::Xor:
    return !(def.flags & (NUW | NSW | Exact)) && is_known(0) && is_known(1);
  case Opcode::ZExt:
  case Opcode::SExt:
  case Opcode::Trunc:
    return !(def.flags & (NUW | NSW | NNeg)) && is_known(0);
  default:
    return false;
  }
}

OpId simplify(Func &f, const ModuleInfo &m, OpId op) {
  Simplifier s{f, m};
  Opcode opc = f[op].opc;
  if (isBinary(opc))
    return s.simplifyBinary(op);
  if (isCast(opc))
    return s.simplifyCast(op);
  switch (opc) {
  case Opcode::ICmp:
    return s.simplifyICmp(op);
  case Opcode::Select:
    return s.simplifySelect(op);
  case Opcode::SMin:
  case Opcode::SMax:
  case Opcode::UMin:
  case Opcode::UMax:
    return s.simplifyMinMax(op);
  case Opcode::FCmp:
    return s.simplifyFCmp(op);
  case Opcode::GEP:
    return s.simplifyGEP(op);
  case Opcode::ExtractElement:
    return s.simplifyExtractElement(op);
  case Opcode::ExtractValue:
    return s.simplifyExtractValue(op);
  case Opcode::Phi:
    return s.simplifyPhi(op);
  case Opcode::Load:
    return s.simplifyLoad(op);
  case Opcode::Call:
    return s.simplifyCall(op);
  case Opcode::Freeze: {
    const OpId v = f.operand(op, 0);
    if (isNeverPoison(f, m, v))
      return v;
    // freeze poison => 0
    if (f[v].opc == Opcode::ConstPoison) {
      const TypeKind kind = m.types[f[v].type].kind;
      if (kind == TypeKind::Int || kind == TypeKind::Float)
        return f.getConst(kind == TypeKind::Int ? Opcode::ConstInt : Opcode::ConstFP, f[v].type, 0);
      if (kind == TypeKind::Ptr || kind == TypeKind::Vector)
        return f.getConst(Opcode::ConstNull, f[v].type, 0);
    }
    return OpId::None;
  }
  default:
    return OpId::None;
  }
}
} // namespace miniopt
