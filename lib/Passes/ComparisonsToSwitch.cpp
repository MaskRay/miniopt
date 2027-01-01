//===- ComparisonsToSwitch.cpp - Merge comparisons with constants ---------===//
#include "Passes/Passes.h"
#include <algorithm>

namespace miniopt {
// Returns what the terminator of `b` compares with constants. `x` is None if it does something else, or if its
// probabilities are known, which the switch would lose.
ComparisonsToSwitch::Test ComparisonsToSwitch::findTest(const Func &f, BlockId b) const {
  const OpId t = f.last(b);
  if (f[t].opc == Opcode::Switch && !f.attachments[t].meta)
    return {f.operand(t, 0), t, 0};
  if (f[t].opc != Opcode::CondBr || f[t].extra || f.attachments[t].meta)
    return {};
  const OpId cond = f.operand(t, 0);
  if (f[cond].opc != Opcode::ICmp || !isEquality(getPred(f[cond])) || f[f.operand(cond, 1)].opc != Opcode::ConstInt)
    return {};
  return {f.operand(cond, 0), cond, getPred(f[cond]) == Pred::EQ};
}

// Returns whether phis have other values on `edge` than on the edge of a case to the same block.
bool ComparisonsToSwitch::hasOtherValues(const Func &f, Edge edge) const {
  const BlockId s = f.succs(edge.block)[edge.index];
  if (f[f.first(s)].opc != Opcode::Phi)
    return false;
  const auto c = std::ranges::find_if(cases, [&](const Case &c) { return f.succs(c.edge.block)[c.edge.index] == s; });
  if (c == cases.end())
    return false;
  const uint32_t i = f.predIndex(c->edge.block, c->edge.index), j = f.predIndex(edge.block, edge.index);
  for (OpId phi : f.phis(s))
    if (f.operand(phi, i) != f.operand(phi, j))
      return true;
  return false;
}

// Adds the cases of `b`. Returns false and adds none if a switch cannot have them together with those of the blocks
// before.
bool ComparisonsToSwitch::addCases(const Func &f, BlockId b, Test test) {
  const uint32_t old_size = cases.size(), num_succs = f.numSuccs(b);
  bool fits = old_size + num_succs <= max_cases && !(old_size && hasOtherValues(f, {b, test.other}));
  for (uint32_t i = 0; i != num_succs && fits; ++i) {
    const OpId constant = f.operand(test.op, f[test.op].opc == Opcode::Switch ? i : 1);
    // The first comparison with a constant decides.
    if (i == test.other || std::ranges::find(cases, constant, &Case::constant) != cases.end())
      continue;
    fits = !old_size || !hasOtherValues(f, {b, i});
    cases.push(temp, {constant, {b, i}});
  }
  while (!fits && cases.size() != old_size)
    cases.pop();
  return fits;
}

bool ComparisonsToSwitch::visit(Func &f, BlockId b) {
  const Test first = findTest(f, b);
  if (first.x == OpId::None)
    return false;
  chain.clear();
  cases.clear();
  Edge other{};
  // The last block may lead back to the first.
  for (BlockId c = b; !contains(chain, c); c = f.succs(other.block)[other.index]) {
    const Test test = findTest(f, c);
    if (test.x != first.x)
      break;
    // A block behind the first has nothing but the test.
    const OpId t = f.last(c);
    if (c != b && (f.numPreds(c) != 1 || f.first(c) != test.op ||
                   (test.op != t && (f.next(test.op) != t || !f.hasOneUse(test.op)))))
      break;
    if (!addCases(f, c, test))
      break;
    chain.push(temp, c);
    other = {c, test.other};
  }
  if (chain.size() < 2 || cases.size() < min_cases)
    return false;

  // The switch gets a block, as the edges of `b` must stay until theirs are copied.
  const BlockId block = f.addBlock();
  Vec<OpId> operands;
  Vec<BlockId> succs;
  auto add = [&](OpId operand, Edge e) {
    operands.push(temp, operand);
    succs.push(temp, f.succs(e.block)[e.index]);
    // The switch skips the blocks between `b` and the successor.
    for (BlockId c : chain) {
      if (c != b)
        f.forgetRecords(c, succs.back(), /*is_erased=*/false);
      if (c == e.block)
        break;
    }
  };
  add(first.x, other);
  for (const Case &c : cases)
    add(c.constant, c.edge);
  const OpId t = f.last(b), new_switch = f.create(Opcode::Switch, f.void_type, 0, operands);
  const uint32_t loc = f.attachments[t].loc;
  f.attachments[new_switch].loc = loc;
  f.append(block, new_switch);
  f.setSuccs(block, succs);
  for (uint32_t i = 0; i != succs.size(); ++i) {
    const Edge e = i ? cases[i - 1].edge : other;
    f.addPred(succs[i], {block, i}, f.predIndex(e.block, e.index));
  }
  for (BlockId c : chain)
    f.keepSuccs(c, {});
  for (BlockId c : chain)
    if (c != b)
      f.eraseBlock(c);
  eraseWithOperands(f, m, t);
  f.appendBr(b, loc, block);
  f.setPreds(block, {{b, 0}});
  f.mergeSuccessor(b);
  return true;
}

bool ComparisonsToSwitch::run(Func &f) {
  bool changed = false;
  for (uint32_t b = 0; b != f.numBlocks(); ++b)
    if (f.first(BlockId(b)) != OpId::None)
      changed |= visit(f, BlockId(b));
  if (changed)
    dt.of = nullptr;
  return changed;
}
} // namespace miniopt
