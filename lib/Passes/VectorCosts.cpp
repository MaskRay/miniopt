//===- VectorCosts.cpp - How wide the vectors of a loop are ---------------===//
#include "Passes/Passes.h"
#include <algorithm>
#include <bit>
#include <cmath>

namespace miniopt {
// Roughly the number of instructions for `op` on `lanes` values with SSE2.
uint32_t LoopVectorize::cost(const Func &f, OpId op, uint32_t lanes) const {
  const Op &def = f[op];
  auto bits_of = [&](OpId v) { return m.types[f[v].type].bits; };
  auto regs = [&](uint32_t bits) { return std::max(1u, lanes * bits / 128); };
  bool is_vector = lanes > 1;
  uint32_t bits = def.opc == Opcode::Store ? bits_of(f.operand(op, 0)) : m.types[def.type].bits, n = regs(bits);
  bool is_int = m.types[def.type].kind == TypeKind::Int;
  auto by_width = [&](uint32_t c8, uint32_t c16, uint32_t c32, uint32_t c64) {
    return !is_vector ? 1 : n * (bits <= 8 ? c8 : bits == 16 ? c16 : bits == 32 ? c32 : c64);
  };
  switch (def.opc) {
  case Opcode::GEP:
    return 0;
  case Opcode::Phi:
    return is_vector && inductionOf(op) ? n : 0;
  case Opcode::Mul:
    return by_width(12, 1, 6, 8);
  case Opcode::Shl:
  case Opcode::LShr:
  case Opcode::AShr:
    if (isInLoop(f, f.operand(op, 1)))
      return by_width(30, 14, 10, 4);
    return def.opc == Opcode::AShr ? by_width(4, 1, 1, 4) : by_width(2, 1, 1, 1);
  case Opcode::FDiv:
    return 4 * n;
  case Opcode::ICmp: {
    if (!is_vector)
      return 1;
    bits = bits_of(f.operand(op, 0));
    n = regs(bits);
    Pred p = getPred(def);
    bool is_unsigned = p >= Pred::UGT && p <= Pred::ULE;
    return p == Pred::EQ || p == Pred::NE ? by_width(1, 1, 1, 3) : by_width(1, 1, 1, 7) + 2 * n * is_unsigned;
  }
  case Opcode::SMin:
  case Opcode::SMax:
  case Opcode::UMin:
  case Opcode::UMax:
    // A comparison and a select.
    return is_vector ? by_width(1, 1, 1, 7) + 2 * n * !isSigned(predOf(def.opc)) + 3 * n : 2;
  case Opcode::FCmp:
    return is_vector ? regs(bits_of(f.operand(op, 0))) : 1;
  case Opcode::Select: {
    if (!is_vector)
      return 1;
    // The mask has the width of what was compared.
    uint32_t mask = 0;
    if (OpId c = f.operand(op, 0); isInLoop(f, c) && (f[c].opc == Opcode::ICmp || f[c].opc == Opcode::FCmp))
      if (uint32_t from = bits_of(f.operand(c, 0)); from != bits)
        mask = 2 * std::max(regs(from), n);
    return 3 * n + mask;
  }
  case Opcode::Trunc:
    if (truncatedInduction(f, op))
      return is_vector ? n : 0;
    return is_vector && bits > 1 ? 2 * regs(bits_of(f.operand(op, 0))) - 1 : 0;
  case Opcode::ZExt:
    return n;
  case Opcode::SExt:
    return is_vector ? 2 * n : 1;
  case Opcode::SIToFP:
  case Opcode::UIToFP: {
    uint32_t from = bits_of(f.operand(op, 0));
    if (!is_vector)
      return 1;
    if (from == 64)
      return 5 * lanes;
    return from == 32 ? (def.opc == Opcode::SIToFP ? n : 5 * n) : 3 * n;
  }
  case Opcode::FPToSI:
  case Opcode::FPToUI:
    if (!is_vector)
      return 1;
    return bits == 32 && def.opc == Opcode::FPToSI ? regs(bits_of(f.operand(op, 0))) : 4 * lanes;
  case Opcode::FPTrunc:
    return regs(bits_of(f.operand(op, 0)));
  case Opcode::Call:
    return m.calls[def.extra].kind == Intrinsic::FMulAdd ? 2 * n : n;
  default:
    return is_int && is_vector ? by_width(1, 1, 1, 1) : n;
  }
}

// Sets width and parts to the fastest choice. Returns false if that is the
// scalar loop.
bool LoopVectorize::chooseWidth(const Func &f, uint64_t count) {
  auto cost_of = [&](uint32_t lanes) {
    uint32_t sum = 0;
    for (uint32_t i = 0; i != body.size(); ++i)
      if (needs[i] & Vector) {
        sum += cost(f, body[i], lanes);
        if (lanes > 1 && isAccess(f[body[i]]))
          for (const Access &a : accesses)
            if (a.op == body[i] && a.step && a.step != int64_t(a.size))
              // Reversed, or one access and an insertion or extraction per lane.
              sum += a.step == -int64_t(a.size) ? std::max(1u, lanes * a.size / 16) : lanes * (a.size == 1 ? 4 : 2);
      }
    // Each lane is extracted.
    for (const Reduction &r : reductions)
      sum += r.num_ops * (lanes > 1 ? 2 * lanes : 1);
    return sum;
  };
  // The narrowest values fill a register.
  uint32_t max_width = 2;
  for (uint32_t i = 0; i != body.size(); ++i)
    if (OpId op = body[i]; needs[i] & Vector)
      if (uint32_t bits = m.types[accessedType(f, op)].bits; bits >= 8)
        max_width = std::max(max_width, 128 / bits);
  constexpr double overhead = 2;
  // A floating-point reduction waits 3 cycles for the iteration before, in which
  // about 15 instructions run.
  auto latency = [&](uint32_t lanes) {
    uint32_t ops = 0;
    for (const Reduction &r : reductions)
      if (m.types[f[r.phi].type].kind == TypeKind::Float)
        ops = std::max(ops, r.num_ops ? r.num_ops * lanes : 1);
    return 15. * ops;
  };
  const double scalar = std::max(cost_of(1) + overhead, latency(1)), iterations = count ? count : 100,
               check = 4 * checks.size() + 2 * steps.size();
  double best = iterations * scalar;
  width = 0;
  for (uint32_t w = 2; w <= max_width && w <= max_lanes; w *= 2) {
    uint32_t vector = cost_of(w);
    for (uint32_t p = 1; p <= 2 && w * p <= max_lanes; ++p) {
      uint32_t lanes = w * p;
      const double time = std::max(vector * p + overhead, latency(lanes));
      if ((count && lanes > count) || (p > 1 && vector > max_interleaved))
        continue;
      double setup = reductions.size() * 2 * std::bit_width(w) + 6;
      double rest = count ? count % lanes : (lanes - 1) / 2.0;
      double total = (iterations - rest) / lanes * time + rest * scalar + setup;
      if (total + (count ? check : 0) >= best)
        continue;
      best = total + (count ? check : 0), width = w, parts = p;
      // The checks are paid for, and lose less than a tenth if they fail.
      double saved = lanes * scalar - time;
      min_count = lanes * std::max(1., std::ceil((setup + check) / saved));
      min_count = std::max(min_count, uint32_t(10 * check / scalar));
    }
  }
  return width != 0;
}
} // namespace miniopt
