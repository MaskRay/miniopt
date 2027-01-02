//===- LoopDeletion.cpp - Loops without effect ----------------------------===//
#include "Passes/Passes.h"

namespace miniopt {
// Whether the loop with the branch at the end of `latch` ends.
bool LoopDeletion::isFinite(const Func &f, uint32_t loop, BlockId latch) const {
  const uint32_t header = li.loops[loop].header;
  // If it leads back to two loops, the metadata may be meant for the other one.
  if (m.loopFacts(f.attachments[f.last(latch)].meta).is_finite && std::ranges::none_of(f.succs(latch), [&](BlockId s) {
        return dt.number[s] <= dt.number[latch] && dt.number[s] != header;
      }))
    return true;
  Counter c;
  if (!findCounter(f, m, dt.rpo[header], latch, c) || li.contains(loop, f, c.bound) ||
      (c.offset != OpId::None && li.contains(loop, f, c.offset)))
    return false;
  // Those that include the bound may wrap around at it.
  return c.pred == Pred::NE || c.pred == Pred::ULT || c.pred == Pred::SLT || c.pred == Pred::UGT || c.pred == Pred::SGT;
}

// Finds the blocks of the loop and the exit. False if the loop has an effect,
// may run forever, or computes something that is used outside.
bool LoopDeletion::isDead(const Func &f, uint32_t loop) {
  auto is_inside = [&](BlockId b) { return li.contains(loop, b); };
  body.clear();
  exit = BlockId::None;
  for (uint32_t i = li.loops[loop].header; i != li.loops[loop].end; ++i) {
    BlockId b = dt.rpo[i];
    if (!li.contains(loop, i) || f.first(b) == OpId::None)
      continue;
    body.push(temp, b);
    for (OpId op : f.ops(b)) {
      if (!isRemovable(m, f[op]) && (!isTerminator(f[op].opc) || f[op].opc == Opcode::Invoke))
        return false;
      for (UseRef u : f.uses(op))
        if (!is_inside(f[u.user].block))
          return false;
    }
    for (BlockId p : f.preds(b))
      if (dt.number[p] >= i && !(dt.dominates(i, dt.number[p]) && isFinite(f, li.loop_of[i], p)))
        return false;
    for (BlockId s : f.succs(b)) {
      if (is_inside(s))
        continue;
      if (exit != BlockId::None && exit != s)
        return false;
      exit = s;
    }
  }
  if (exit == BlockId::None)
    return false;
  way_out = 0;
  while (!is_inside(f.preds(exit)[way_out]))
    ++way_out;
  // A phi there may tell the ways out of the loop apart, or the way past it from
  // a block that also leads into it.
  for (uint32_t i = 0; i != f.numPreds(exit); ++i) {
    const BlockId p = f.preds(exit)[i];
    if (is_inside(p) || contains(f.succs(p), body[0]))
      for (OpId phi : f.phis(exit))
        if (f.operand(phi, i) != f.operand(phi, way_out))
          return false;
  }
  return true;
}

bool LoopDeletion::run(Func &f) {
  li.require(f, dt);
  bool changed = false;
  for (uint32_t loop = 0; loop != li.loops.size(); ++loop) {
    if (!isDead(f, loop))
      continue;
    // Lead the edges into the loop to the exit, with the phi operands of an edge
    // out of it.
    BlockId header = body[0];
    for (BlockId b : body)
      f.forgetRecords(b, exit);
    for (uint32_t i = 0; i != f.numPreds(header); ++i)
      if (!li.contains(loop, f.preds(header)[i]))
        f.addPred(exit, f.predEdge(header, i), way_out);
    for (BlockId b : body)
      for (uint32_t i = 0; i != f.numSuccs(b); ++i)
        if (f.succs(b)[i] == exit)
          f.removePred(exit, f.predIndex(b, i));
    for (BlockId b : body)
      f.eraseBlock(b);
    ++stats.deleted_loops;
    changed = true;
  }
  if (changed)
    dt.compute(f);
  return changed;
}
} // namespace miniopt
