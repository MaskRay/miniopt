//===- Simplify.h - Folds that create no instruction -----------*- C++ -*-===//
#pragma once

#include "IR/IR.h"
#include <optional>
#include <span>

namespace miniopt {
// Predicates of ICmp in LLVM's order.
enum class Pred : uint8_t { EQ, NE, UGT, UGE, ULT, ULE, SGT, SGE, SLT, SLE };

inline Pred getPred(const Op &def) { return Pred(def.flags >> PredShift); }
inline unsigned predFlags(Pred p) { return unsigned(p) << PredShift; }
constexpr bool isSigned(Pred p) { return p >= Pred::SGT; }
constexpr bool isEquality(Pred p) { return p <= Pred::NE; }
constexpr Pred toUnsigned(Pred p) { return isSigned(p) ? Pred(int(p) - int(Pred::SGT) + int(Pred::UGT)) : p; }
// The orders come in fours, >, >=, <, <=, from UGT = 2 and from SGT = 6 on.
constexpr Pred invertPred(Pred p) { return isEquality(p) ? Pred(int(p) ^ 1) : Pred((int(p) - 2 ^ 3) + 2); }
// The predicate for exchanged operands.
constexpr Pred swapPred(Pred p) { return isEquality(p) ? p : Pred((int(p) - 2 ^ 2) + 2); }
// > for >=, < for <=, and the reverse.
constexpr Pred flipStrictness(Pred p) { return Pred((int(p) - 2 ^ 1) + 2); }
static_assert(invertPred(Pred::UGT) == Pred::ULE && invertPred(Pred::SGE) == Pred::SLT);
static_assert(swapPred(Pred::UGE) == Pred::ULE && swapPred(Pred::SLT) == Pred::SGT);
static_assert(flipStrictness(Pred::ULE) == Pred::ULT && flipStrictness(Pred::SGT) == Pred::SGE);
bool evaluate(Pred p, uint64_t a, uint64_t b, unsigned bits);

inline bool isCommutative(Opcode opc) {
  return opc == Opcode::Add || opc == Opcode::Mul || opc == Opcode::And || opc == Opcode::Or || opc == Opcode::Xor ||
         opc == Opcode::FAdd || opc == Opcode::FMul;
}

// Flags of a GEP that adds the constant offsets of two.
inline unsigned mergeOffsetFlags(unsigned a, unsigned b) {
  unsigned both = a & b;
  return both & InBounds ? both : both & ~unsigned(NSW);
}

// The values for which a comparison with a constant is true: `size` of them
// from `begin` on, modulo a power of two. 0: none or all.
struct ValueRange {
  uint64_t begin, size, mask;

  ValueRange(Pred p, uint64_t c, unsigned bits) : mask(lowBits(bits)) {
    uint64_t min = isSigned(p) ? 1ull << (bits - 1) : 0, distance = (c - min) & mask;
    p = toUnsigned(p);
    bool is_above = p == Pred::UGT || p == Pred::UGE;
    bool is_next = p == Pred::NE || p == Pred::UGT;
    begin = p == Pred::ULT || p == Pred::ULE ? min : (c + is_next) & mask;
    size = p == Pred::EQ   ? 1
           : p == Pred::NE ? mask
           : is_above      ? mask - distance + (p == Pred::UGE)
                           : distance + (p == Pred::ULE);
    size &= mask;
  }
  bool contains(const ValueRange &r) const {
    uint64_t distance = (r.begin - begin) & mask;
    return distance < size && r.size <= size - distance;
  }
};

// Returns the constant data from `ptr` to the end of its variable, or an empty span.
std::span<const uint8_t> constantData(const Func &f, const ModuleInfo &m, OpId ptr);
// Returns the length of the constant string at `ptr`, or nullopt.
std::optional<uint64_t> stringLength(const Func &f, const ModuleInfo &m, OpId ptr);

// An existing value or a constant that equals the result of `op`, or None.
// The operands of `op` are not replaced by other values already.
OpId simplify(Func &f, const ModuleInfo &m, OpId op);
} // namespace miniopt
