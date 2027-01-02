//===- JumpThreading.cpp - Skip branches that a predecessor decides -------===//
#include "Passes/Passes.h"
#include "Passes/Simplify.h"
#include <algorithm>

namespace miniopt {
constexpr uint32_t none = ~0u;

// Whether `v` is a constant, or another block than `b` branches on it.
bool JumpThreading::mayBeKnown(const Func &f, BlockId b, OpId v) const {
  if (isConstant(f[v].opc))
    return true;
  // No branch uses a copy of this round.
  const Branches x = uint32_t(v) < branches.size() ? branches[v] : Branches();
  return x.has_several || (x.block != BlockId::None && x.block != b);
}

// Returns the constant that stands for `v` at the end of `p` in a copy of the block of `v`, or `v`. repairUses() would
// put it there only after the round, so a chain of blocks that test the same flag would need a round for each.
OpId JumpThreading::readCopy(const Func &f, OpId v, BlockId p) const {
  const BlockId b = f[v].block;
  if (isConstant(f[v].opc) || uint32_t(b) >= is_dead.size() || !is_dead[b] || uint32_t(p) >= dt.number.size())
    return v;
  const Threaded &t = threaded[threaded_index[b]];
  // Searching the copies of a switch would be quadratic.
  for (uint32_t i = 0; t.num_blocks <= 3 && i != t.num_blocks - 1; ++i) {
    const BlockId s = f.succs(copy_blocks[t.first_block + i])[0];
    // `s` had `b` as its only predecessor, and has the copy now. If `s` is threaded, its own copies may lead to `p`.
    if (uint32_t(s) < dt.number.size() && f.numPreds(s) == 2 && threaded_index[s] == none &&
        dt.dominates(dt.number[s], dt.number[p])) {
      assert(live_out_index[v] != none);
      const OpId copy = values[t.first_value + i * t.num_live_outs + live_out_index[v]];
      return isConstant(f[copy].opc) ? copy : v;
    }
  }
  return v;
}

// The value of `v` on the edge from `p` to `b` if a branch on it, or a copy of its block, decides that, or v.
OpId JumpThreading::lookUp(Func &f, BlockId b, OpId v, BlockId p) const {
  v = readCopy(f, v, p);
  if (isConstant(f[v].opc))
    return v;
  for (UseRef u : f.uses(v)) {
    BlockId q = f[u.user].block;
    if (f[u.user].opc != Opcode::CondBr || f.succs(q)[0] == f.succs(q)[1])
      continue;
    for (uint32_t i = 0; i != 2; ++i) {
      BlockId s = f.succs(q)[i];
      // A copy of this round has no number, and s does not dominate p anymore if
      // it has a copy.
      if (q == p ? s == b
                 : f.numPreds(s) == 1 && uint32_t(p) < dt.number.size() && uint32_t(s) < dt.number.size() &&
                       threaded_index[s] == none && dt.dominates(dt.number[s], dt.number[p]))
        return getInt(f, f[v].type, !i);
    }
  }
  return v;
}

// Whether `v` depends on a phi of `b`, or on a value from above, that some
// predecessor may know.
bool JumpThreading::mayFold(const Func &f, BlockId b, OpId v, unsigned depth) const {
  if (f[v].block != b)
    return !isConstant(f[v].opc) && mayBeKnown(f, b, v);
  OperandRange vs = f.operands(v);
  if (f[v].opc == Opcode::Phi)
    return std::ranges::any_of(vs, [&](OpId o) { return mayBeKnown(f, b, o); });
  return depth && isArithmetic(f[v].opc) &&
         std::ranges::any_of(vs, [&](OpId o) { return mayFold(f, b, o, depth - 1); });
}

// The value of `v` at the end of `b` after predecessor `i`, or v if that is
// not known.
OpId JumpThreading::evaluate(Func &f, BlockId b, OpId v, uint32_t i, unsigned depth) {
  const Op def = f[v];
  if (def.block != b)
    return lookUp(f, b, v, f.preds(b)[i]);
  if (def.opc == Opcode::Phi)
    return lookUp(f, b, f.operand(v, i), f.preds(b)[i]);
  if (!depth || !isArithmetic(def.opc))
    return v;
  OpId known[3];
  uint32_t num = def.numOperands();
  assert(num <= std::size(known));
  bool changed = false;
  for (uint32_t j = 0; j != num; ++j) {
    known[j] = evaluate(f, b, f.operand(v, j), i, depth - 1);
    changed |= known[j] != f.operand(v, j);
  }
  if (!changed)
    return v;
  OpId trial = f.create(def.opc, def.type, def.flags, {known, num}, def.extra);
  f.insertBefore(f.last(b), trial);
  OpId result = simplify(f, m, trial);
  f.erase(trial);
  return result == OpId::None ? v : result;
}

// Fills live_outs. Returns whether `b` may be copied.
bool JumpThreading::collect(const Func &f, BlockId b) {
  uint32_t size = 0;
  live_outs.clear();
  for (OpId op : f.ops(b)) {
    const Op &def = f[op];
    if (def.opc == Opcode::LandingPad || def.opc == Opcode::Alloca ||
        (def.opc == Opcode::Call && m.calls[def.extra].no_duplicate))
      return false;
    if (def.opc != Opcode::Phi && op != f.last(b))
      size += def.opc == Opcode::Call ? 1 + def.numOperands() : 1;
    for (UseRef u : f.uses(op))
      if (blockOfUse(f, u) != b) {
        live_outs.push(temp, op);
        break;
      }
  }
  return size <= max_size;
}

// Copies `b` for the predecessors that lead to successor `way`.
void JumpThreading::copyFor(Func &f, BlockId b, uint32_t way) {
  BlockId to = f.addBlock(), s = f.succs(b)[way];
  is_header.push(temp, false);
  OpId t = f.last(b), br = f.appendBr(to, f.attachments[t].loc, s);
  Vec<Edge> preds;
  for (uint32_t i = 0; i != ways.size(); ++i)
    if (ways[i] == way)
      preds.push(temp, f.predEdge(b, i));
  f.setPreds(to, preds);

  auto copy_records = [&](uint32_t list) {
    f.copyRecords(f, list, f.prev(br), to, [&](OpId v) { return getCopy(f, b, v); });
  };
  bool seen_non_phi = false;
  for (OpId op : f.ops(b)) {
    if (f[op].opc != Opcode::Phi && !std::exchange(seen_non_phi, true))
      copy_records(f.recordsAt(b));
    if (op == t)
      break;
    const Op def = f[op];
    operands.clear();
    if (def.opc == Opcode::Phi) {
      for (uint32_t i = 0; i != ways.size(); ++i)
        if (ways[i] == way)
          operands.push(temp, readCopy(f, f.operand(op, i), f.preds(b)[i]));
      if (isConstant(f[operands[0]].opc) && std::ranges::count(operands, operands[0]) == operands.size()) {
        copies[op] = operands[0];
        continue;
      }
    } else {
      for (OpId v : f.operands(op))
        operands.push(temp, getCopy(f, b, v));
    }
    OpId copy = f.create(def.opc, def.type, def.flags, operands, def.extra);
    f.attachments[copy] = f.attachments[op];
    f.insertBefore(br, copy);
    copies[op] = copy;
    if (def.opc == Opcode::Phi)
      continue;
    ++stats.threading_copied;
    OpId v = simplify(f, m, copy);
    if (v == OpId::None) {
      copy_records(f.recordsAfter(op));
      continue;
    }
    // The repair of another block has to find each use of its values.
    if (!isConstant(f[v].opc) && f[v].block != to) {
      operands.assign(temp, preds.size(), v);
      v = f.create(Opcode::Phi, def.type, 0, operands);
      f.insertBefore(f.first(to), v);
    }
    copies[op] = v;
    if (isRemovable(m, f[copy]))
      f.erase(copy);
    copy_records(f.recordsAfter(op));
  }

  f.addPred(s, {to, 0}, f.predIndex(b, way), [&](OpId v) { return getCopy(f, b, v); });
  copy_blocks.push(temp, to);
  for (OpId v : live_outs)
    values.push(temp, copies[v]);
}

// Leaves the uses of the values of `b` in other blocks to repairUses().
bool JumpThreading::thread(Func &f, BlockId b) {
  OpId t = f.last(b);
  // A second way into a loop would make it irreducible.
  if ((f[t].opc != Opcode::CondBr && f[t].opc != Opcode::Switch) || is_header[b])
    return false;
  OpId cond = f.operand(t, 0);
  if (!mayFold(f, b, cond, 4) || !collect(f, b))
    return false;
  ways.clear();
  for (uint32_t i = 0; i != f.numPreds(b); ++i) {
    OpId v = evaluate(f, b, cond, i, 4);
    uint32_t way = f[v].opc == Opcode::ConstInt ? takenSucc(f, t, v) : none;
    ways.push(temp, way != none && !is_header[f.succs(b)[way]] ? way : none);
  }
  const uint32_t first_block = copy_blocks.size(), first_value = values.size();
  uint32_t num_copies = 0;
  for (uint32_t way = 0; way != f.numSuccs(b); ++way)
    if (contains(ways, way)) {
      copyFor(f, b, way);
      ++num_copies;
    }
  if (!num_copies)
    return false;
  for (uint32_t i = ways.size(); i--;)
    if (ways[i] != none) {
      f.removePred(b, i);
      ++stats.threaded;
    }
  copy_blocks.push(temp, b);
  for (uint32_t i = 0; i != live_outs.size(); ++i) {
    values.push(temp, live_outs[i]);
    live_out_index[live_outs[i]] = i;
  }
  threaded_index[b] = threaded.push(temp, {first_block, num_copies + 1, first_value, live_outs.size()});
  is_dead[b] = std::ranges::all_of(f.preds(b), [&](BlockId p) { return uint32_t(p) < is_dead.size() && is_dead[p]; });
  return true;
}

void JumpThreading::repairUses(Func &f) {
  repair.init(f);
  Vec<BlockId> blocks;
  Vec<OpId> defs;
  for (const auto [first_block, num_blocks, first_value, num_live_outs] : threaded) {
    auto is_reachable = [&](uint32_t i) { return dt.number[copy_blocks[first_block + i]] != DomTree::none; };
    blocks.clear();
    for (uint32_t i = 0; i != num_blocks; ++i)
      if (is_reachable(i))
        blocks.push(temp, copy_blocks[first_block + i]);
    repair.setBlocks(blocks);
    for (uint32_t l = 0; l != num_live_outs && !blocks.empty(); ++l) {
      defs.clear();
      for (uint32_t i = 0; i != num_blocks; ++i)
        if (is_reachable(i))
          defs.push(temp, values[first_value + i * num_live_outs + l]);
      repair.repair(f, values[first_value + (num_blocks - 1) * num_live_outs + l], defs);
    }
  }
}

bool JumpThreading::run(Func &f) {
  bool any = false;
  for (;;) {
    dt.require(f);
    is_header.assign(temp, f.numBlocks(), false);
    threaded_index.assign(temp, f.numBlocks(), none);
    is_dead.assign(temp, f.numBlocks(), false);
    for (uint32_t i = 0; i != dt.rpo.size(); ++i)
      for (BlockId s : f.succs(dt.rpo[i]))
        if (dt.number[s] <= i)
          is_header[s] = true;
    branches.assign(temp, f.numOps(), {});
    for (BlockId b : dt.rpo)
      if (const OpId t = f.last(b); f[t].opc == Opcode::CondBr) {
        Branches &x = branches[f.operand(t, 0)];
        x.has_several = x.block != BlockId::None;
        x.block = b;
      }
    copies.assign(temp, f.numOps(), OpId::None);
    live_out_index.assign(temp, f.numOps(), none);
    threaded.clear();
    copy_blocks.clear();
    values.clear();
    for (BlockId b : dt.rpo)
      thread(f, b);
    if (threaded.empty())
      break;
    any = true;
    dt.compute(f);
    removeUnreachable(f, dt.rpo);
    repairUses(f);
  }
  if (any)
    f.removeDead(m);
  return any;
}
} // namespace miniopt
