//===- LowerExpect.cpp - __builtin_expect to probabilities of branches ----===//
#include "Passes/Passes.h"
#include <bit>

namespace miniopt {
// a && b: %phi = phi i1 [ false, %test_a ], [ %b, %test_b ]
// If `phi` is `expected` with probability `p`, a branch that leads to it with another constant, as %test_a does with
// false, takes this edge with probability 1 - `p`.
void LowerExpect::markPhi(Func &f, OpId phi, uint64_t expected, uint32_t p) {
  const BlockId b = f[phi].block;
  for (uint32_t i = 0; i != f[phi].numOperands(); ++i) {
    const OpId v = f.operand(phi, i), t = f.last(f.preds(b)[i]);
    // A branch that has a probability has its own __builtin_expect or !prof, which is more precise.
    if (f[v].opc != Opcode::ConstInt || f.constBits(v) == expected || f[t].opc != Opcode::CondBr || f[t].extra)
      continue;
    f[t].extra = f.succs(f[t].block)[0] == b ? invertProbability(p) : p;
  }
}

// Sets the probabilities of the branches that depend on `op`, a call of llvm.expect whose argument is `expected` with
// probability `p`.
void LowerExpect::lower(Func &f, OpId op, OpId expected, uint32_t p) {
  for (UseRef u : f.uses(op)) {
    if (f[u.user].opc == Opcode::CondBr)
      f[u.user].extra = f.constBits(expected) ? p : invertProbability(p);
    if (f[u.user].opc != Opcode::ICmp || !isEquality(getPred(f[u.user])) ||
        f[f.operand(u.user, 1)].opc != Opcode::ConstInt)
      continue;
    const bool is_true = (f.operand(u.user, 1) == expected) == (getPred(f[u.user]) == Pred::EQ);
    for (UseRef branch : f.uses(u.user))
      if (f[branch.user].opc == Opcode::CondBr)
        f[branch.user].extra = is_true ? p : invertProbability(p);
  }
  OpId v = f.operand(op, 0);
  uint64_t bits = f.constBits(expected);
  for (;; v = f.operand(v, 0)) {
    if (f[v].opc == Opcode::Xor && f[f.operand(v, 1)].opc == Opcode::ConstInt)
      bits ^= f.constBits(f.operand(v, 1));
    else if (f[v].opc == Opcode::ZExt || f[v].opc == Opcode::SExt)
      bits &= lowBits(m.types[f[f.operand(v, 0)].type].bits);
    else
      break;
  }
  if (f[v].opc == Opcode::Phi)
    markPhi(f, v, bits, p);
}

bool LowerExpect::run(Func &f) {
  if (!m.has_expect)
    return false;
  bool changed = false;
  for (uint32_t b = 0; b != f.numBlocks(); ++b)
    for (OpId op = f.first(BlockId(b)), next; op != OpId::None; op = next) {
      next = f.next(op);
      if (f[op].opc != Opcode::Call)
        continue;
      const Intrinsic kind = m.calls[f[op].extra].kind;
      if (kind != Intrinsic::Expect && kind != Intrinsic::ExpectWithProbability)
        continue;
      // The defaults of LLVM's -likely-branch-weight and -unlikely-branch-weight.
      uint32_t p = toProbability(2000, 1);
      if (kind == Intrinsic::ExpectWithProbability)
        p = std::clamp(std::bit_cast<double>(f.constBits(f.operand(op, 2))) * certain, 1., certain - 1.);
      if (const OpId expected = f.operand(op, 1); f[expected].opc == Opcode::ConstInt)
        lower(f, op, expected, p);
      f.replaceAllUses(op, f.operand(op, 0));
      f.erase(op);
      changed = true;
    }
  return changed;
}
} // namespace miniopt
