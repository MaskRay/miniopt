//===- LoopRotate.cpp - Move the test of a loop to its bottom -------------===//
#include "Passes/Passes.h"
#include "Passes/Simplify.h"
#include <algorithm>

namespace miniopt {
bool LoopRotate::canRotate(const Func &f, uint32_t loop) const {
  BlockId h = li.headerOf(loop);
  if (f[f.last(h)].opc != Opcode::CondBr)
    return false;
  auto in_loop = [&](BlockId b) { return li.contains(loop, b); };
  BlockRange succs = f.succs(h);
  if (in_loop(succs[0]) == in_loop(succs[1]) || succs[0] == h || succs[1] == h)
    return false;
  // A test at the bottom already.
  for (BlockId p : f.preds(h))
    if (in_loop(p))
      for (BlockId s : f.succs(p))
        if (!in_loop(s))
          return false;
  // LLVM's rotation-max-header-size.
  uint32_t cost = 0;
  for (OpId op : f.ops(h)) {
    Opcode opc = f[op].opc;
    if (opc == Opcode::LandingPad || (opc == Opcode::Call && m.calls[f[op].extra].no_duplicate))
      return false;
    if (opc != Opcode::Phi && !li.isInvariant(loop, f, op))
      cost += opc == Opcode::Call ? 1 + f[op].numOperands() : 1;
  }
  return cost <= 16;
}

// Changes the control flow. Uses of the values of the header outside of it are
// wrong until run() repairs them.
void LoopRotate::rotate(Func &f, uint32_t loop) {
  BlockId h = li.headerOf(loop), p = li.getPreheader(loop, f);
  uint32_t entry = f.predIndex(p, 0);
  OpId t = f.last(h), br = f.last(p);
  uint32_t copies_begin = copies.size();
  Vec<OpId> operands;
  auto get_first = [&](OpId v) { return uint32_t(v) < first_of.size() && first_of[v] != OpId::None ? first_of[v] : v; };
  auto copy_records = [&](uint32_t list) { f.copyRecords(f, list, f.prev(br), p, get_first); };
  bool seen_non_phi = false;
  for (OpId op = f.first(h), next;; op = next) {
    next = f.next(op);
    const Op def = f[op];
    if (def.opc != Opcode::Phi && !std::exchange(seen_non_phi, true))
      copy_records(f.recordsAt(h));
    if (op == t)
      break;
    uint32_t records = f.recordsAfter(op);
    if (def.opc == Opcode::Phi) {
      first_of[op] = f.operand(op, entry);
      copies.push(temp, {op, first_of[op]});
      continue;
    }
    // It runs in the preheader in the same order, so it may even trap.
    bool can_move =
        isArithmetic(def.opc) || (def.opc == Opcode::Call && m.calls[def.extra].isPure() && !m.calls[def.extra].reads);
    if (can_move && li.isInvariant(loop, f, op)) {
      f.moveBefore(br, op);
      copy_records(records);
      ++stats.loop_rotate.hoisted;
      continue;
    }
    operands.clear();
    for (OpId v : f.operands(op))
      operands.push(temp, get_first(v));
    OpId new_op = f.create(def.opc, def.type, def.flags, operands, def.extra);
    f.attachments[new_op] = f.attachments[op];
    f.insertBefore(br, new_op);
    OpId first = new_op;
    if (OpId v = simplify(f, m, new_op); v != OpId::None) {
      first = v;
      if (isRemovable(m, f[new_op]))
        f.erase(new_op);
    }
    ++stats.loop_rotate.copied;
    first_of[op] = first;
    copy_records(records);
    copies.push(temp, {op, first});
  }

  OpId cond = f.operand(t, 0);
  if (first_of[cond] != OpId::None)
    cond = first_of[cond];
  BlockId succs[] = {f.succs(h)[0], f.succs(h)[1]};
  uint32_t inside = !li.contains(loop, succs[0]);
  bool enters = f[cond].opc == Opcode::ConstInt && f.constBits(cond) == !inside;
  f.removePred(h, entry);
  if (!enters) {
    OpId operand[] = {cond};
    OpId test = f.create(Opcode::CondBr, f[t].type, f[t].flags, operand, f[t].extra);
    f.attachments[test].loc = f.attachments[t].loc;
    f.erase(br);
    f.append(p, test);
    f.setSuccs(p, succs);
  }
  for (uint32_t i = 0; i != 2; ++i)
    if (!enters || i == inside)
      f.addPred(succs[i], {p, enters ? 0 : i}, f.predIndex(h, i));

  // The new preheader; the next pass needs one.
  if (!enters) {
    const uint32_t num_preds = f.numPreds(succs[inside]);
    f.splitPreds(succs[inside], [&](uint32_t i) { return i + 1 == num_preds; });
  }

  for (uint32_t c = copies_begin; c != copies.size(); ++c)
    first_of[copies[c].original] = OpId::None;
  rotations.push(temp, {h, p, copies.size()});
  ++stats.loop_rotate.rotated;
}

bool LoopRotate::run(Func &f) {
  li.require(f, dt);
  bool any = false;
  for (uint32_t loop = 0; loop != li.loops.size(); ++loop)
    any |= canRotate(f, loop);
  if (!any)
    return false;
  insertPreheaders(f, dt, li);

  // From the last header to the first: a copy may use values of a header above,
  // whose uses are repaired later. The numbers of blocks stay those of before.
  Vec<uint32_t> chosen;
  for (uint32_t loop = 0; loop != li.loops.size(); ++loop)
    if (canRotate(f, loop))
      chosen.push(temp, loop);
  rotations.clear();
  copies.clear();
  first_of.assign(temp, f.numOps(), OpId::None);
  for (uint32_t loop : chosen)
    rotate(f, loop);

  dt.compute(f);
  repair.init(f);
  uint32_t c = 0;
  for (const Rotation &r : rotations) {
    BlockId blocks[] = {r.header, r.preheader};
    repair.setBlocks(blocks);
    for (; c != r.copies_end; ++c) {
      OpId values[] = {copies[c].original, copies[c].first};
      repair.repair(f, copies[c].original, values);
    }
  }
  f.removeDead(m);
  return true;
}
} // namespace miniopt
