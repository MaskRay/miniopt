//===- LoopUnroll.cpp - Replace short loops by their iterations -----------===//
// Copies iteration after iteration and simplifies each op on the way, so that
// the test of the loop folds and the size is that of what is left. A loop whose
// test does not fold, or that gets too large, stays as it was.
#include "Passes/Passes.h"
#include "Passes/Simplify.h"
#include <algorithm>

namespace miniopt {
// Whether `v` may be a constant in the first iteration: it depends only on
// phis of the header, constants, and pointers, which may be compared with each
// other.
bool LoopUnroll::mayFold(const Func &f, OpId v, uint32_t loop, unsigned &budget) const {
  const Op &def = f[v];
  if (!li.contains(loop, f, v))
    return isConstant(def.opc) || m.types[def.type].kind == TypeKind::Ptr;
  BlockId h = li.headerOf(loop);
  if (def.opc == Opcode::Phi && def.numOperands() == 1)
    return mayFold(f, f.operand(v, 0), loop, budget);
  if (def.opc == Opcode::Phi)
    return def.block == h && mayFold(f, f.operand(v, li.contains(loop, f.preds(h)[0])), loop, budget);
  if (def.opc == Opcode::Load) {
    OpId object = f.operand(v, 0);
    while (f[object].opc == Opcode::GEP)
      object = f.operand(object, 0);
    if (f[object].opc != Opcode::ConstSymbol || !m.symbols[f[object].extra].data)
      return false;
  } else if (!isArithmetic(def.opc)) {
    return false;
  }
  if (!budget)
    return false;
  --budget;
  for (OpId x : f.operands(v))
    if (!mayFold(f, x, loop, budget))
      return false;
  return true;
}

// Fills body and live_outs, and sets size to that of the loop. Returns whether `loop` may be copied.
bool LoopUnroll::collect(const Func &f, uint32_t loop) {
  body.clear();
  live_outs.clear();
  uint32_t num_ops = 0;
  size = 0;
  bool has_test = false;
  unsigned budget = 32;
  for (uint32_t i = li.loops[loop].header; i != li.loops[loop].end; ++i) {
    if (!li.contains(loop, i))
      continue;
    body.push(temp, i);
    // An irreducible loop inside: a block can be reached after its turn.
    for (BlockId s : f.succs(dt.rpo[i]))
      if (dt.number[s] <= i && li.contains(loop, s) && !dt.dominates(dt.number[s], i))
        return false;
    if (OpId t = f.last(dt.rpo[i]); f[t].opc == Opcode::CondBr || f[t].opc == Opcode::Switch)
      for (BlockId s : f.succs(dt.rpo[i]))
        has_test = has_test || (!li.contains(loop, s) && mayFold(f, f.operand(t, 0), loop, budget));
    for (OpId op : f.ops(dt.rpo[i])) {
      is_invariant[op] = isArithmetic(f[op].opc) && std::ranges::all_of(f.operands(op), [&](OpId v) {
                           return !li.contains(loop, f, v) || is_invariant[v];
                         });
      if ((isCall(f[op].opc) && m.calls[f[op].extra].no_duplicate) || ++num_ops > max_copied)
        return false;
      if (f[op].opc != Opcode::Phi)
        size += isCall(f[op].opc) ? 1 + f[op].numOperands() : 1;
    }
  }
  if (!has_test)
    return false;
  for (uint32_t n : body)
    for (OpId op : f.ops(dt.rpo[n])) {
      bool is_live_out = is_recorded[op];
      for (UseRef u : f.uses(op))
        is_live_out |= !li.contains(loop, blockOfUse(f, u));
      if (is_live_out)
        live_outs.push(temp, {op, n});
    }
  return true;
}

// The copy of edge `i` into `b`, from None if there is none.
Edge LoopUnroll::copyOfPred(const Func &f, BlockId b, uint32_t i) const {
  Edge e = f.predEdge(b, i);
  uint32_t p = dt.number[e.block];
  if (copy_of[p] == BlockId::None || taken[p] == ~0u)
    return {copy_of[p], e.index};
  return {taken[p] == e.index ? copy_of[p] : BlockId::None, 0};
}

void LoopUnroll::copyPhis(Func &f, uint32_t n) {
  BlockId b = dt.rpo[n], to = copy_of[n];
  Vec<uint32_t> edges;
  Vec<Edge> preds;
  bool is_header = false;
  for (uint32_t i = 0; i != f.numPreds(b); ++i)
    is_header |= dt.number[f.preds(b)[i]] >= n;
  for (uint32_t i = 0; i != f.numPreds(b); ++i) {
    Edge e = is_header ? Edge{BlockId::None, 0} : copyOfPred(f, b, i);
    if (is_header || e.block != BlockId::None) {
      edges.push(temp, i);
      preds.push(temp, e);
    }
  }
  f.setPreds(to, preds);
  if (is_header)
    inner_headers.push(temp, n);
  for (OpId op : f.phis(b)) {
    OpId v = OpId::None;
    if (!is_header) {
      v = getCopy(f.operand(op, edges[0]));
      for (uint32_t i : edges)
        if (getCopy(f.operand(op, i)) != v)
          v = OpId::None;
    }
    if (v == OpId::None) {
      v = f.createPhi(f[op].type, f[op].flags, edges.size());
      for (uint32_t i = 0; i != edges.size(); ++i)
        f.initOperand(v, i,
                      is_header ? f.getConst(Opcode::ConstPoison, f[op].type, 0) : getCopy(f.operand(op, edges[i])));
      f.attachments[v] = f.attachments[op];
      f.append(to, v);
      ++size;
    }
    copies[op] = v;
  }
}

// The copies of the values over the back edges exist now.
void LoopUnroll::finishPhis(Func &f, uint32_t n) {
  BlockId b = dt.rpo[n], to = copy_of[n];
  for (uint32_t i = f.numPreds(b); i--;) {
    Edge e = copyOfPred(f, b, i);
    if (e.block == BlockId::None) {
      f.removePred(to, i);
      continue;
    }
    f.setPred(to, i, e);
    for (OpId op : f.phis(b))
      f.setOperand(copies[op], i, getCopy(f.operand(op, i)));
  }
}

// GEP (GEP X, C1), C2: a pointer that each iteration moves does not become a
// chain, and its test can fold.
void LoopUnroll::mergeOffsets(Func &f, Op &def) {
  auto is_const64 = [&](OpId v) { return f[v].opc == Opcode::ConstInt && m.types[f[v].type].bits == 64; };
  OpId base = operands[0];
  if (f[base].opc != Opcode::GEP || !is_const64(operands[1]) || !is_const64(f.operand(base, 1)))
    return;
  uint64_t offset = f.constBits(operands[1]) * def.extra + f.constBits(f.operand(base, 1)) * f[base].extra;
  operands[0] = f.operand(base, 0);
  operands[1] = getInt(f, f[operands[1]].type, offset);
  def.flags = mergeOffsetFlags(def.flags, f[base].flags);
  def.extra = 1;
}

static bool isStored(const Func &f, OpId v) {
  for (UseRef u : f.uses(v))
    if (f[u.user].opc == Opcode::Store && !u.n)
      return true;
  return false;
}

void LoopUnroll::copyOp(Func &f, OpId op, BlockId to) {
  operands.clear();
  for (OpId v : f.operands(op))
    operands.push(temp, getCopy(v));
  Op def = f[op];
  if (def.opc == Opcode::GEP)
    mergeOffsets(f, def);
  OpId new_op = f.create(def.opc, def.type, def.flags, operands, def.extra);
  f.attachments[new_op] = f.attachments[op];
  f.append(to, new_op);
  copies[op] = new_op;
  ++num_copied;
  if (OpId v = simplify(f, m, new_op); v != OpId::None) {
    copies[op] = v;
    if (isRemovable(m, f[new_op])) {
      f.erase(new_op);
      return;
    }
  }
  // GVN merges equal copies. Casts are mostly free, and addressing modes take constant offsets, but an address that is
  // stored needs an instruction.
  if (isCast(def.opc) || is_invariant[op])
    return;
  uint32_t cost = 1;
  bool is_fixed = def.opc == Opcode::Store;
  if (isCall(def.opc)) {
    cost += def.numOperands();
    is_fixed = !m.calls[def.extra].is_intrinsic;
  } else if (def.opc == Opcode::GEP && f[operands[1]].opc == Opcode::ConstInt) {
    cost = is_fixed = isStored(f, op);
  } else if (def.opc == Opcode::Br) {
    cost = 0;
  }
  size += cost;
  num_fixed += is_fixed ? cost : 0;
}

// Returns whether a test that may leave the loop was decided.
bool LoopUnroll::copyTerminator(Func &f, uint32_t loop, uint32_t n, BlockId &next_header) {
  BlockId b = dt.rpo[n], from = copy_of[n];
  OpId t = f.last(b);
  uint32_t only = ~0u;
  if (f[t].opc == Opcode::CondBr || f[t].opc == Opcode::Switch)
    if (OpId cond = getCopy(f.operand(t, 0)); f[cond].opc == Opcode::ConstInt)
      only = takenSucc(f, t, cond);
  taken[n] = only;

  bool may_leave = false, is_latch = false;
  succs.clear();
  for (uint32_t i = 0; i != f.numSuccs(b); ++i) {
    BlockId s = f.succs(b)[i];
    bool inside = li.contains(loop, s);
    may_leave |= !inside;
    if (only != ~0u && i != only)
      continue;
    if (!inside) {
      uint32_t like = f.predIndex(b, i);
      exits.push(temp, {{from, succs.size()}, s, like, exit_values.size()});
      succs.push(temp, s);
      for (OpId phi : f.phis(s))
        exit_values.push(temp, getCopy(f.operand(phi, like)));
      continue;
    }
    bool is_header = dt.number[s] == li.loops[loop].header;
    is_latch |= is_header;
    BlockId &copy = is_header ? next_header : copy_of[dt.number[s]];
    if (copy == BlockId::None)
      copy = f.addBlock();
    succs.push(temp, copy);
  }

  if (only == ~0u) {
    copyOp(f, t, from);
    if (is_latch)
      f.attachments[f.last(from)].meta = 0; // Facts about the loop.
  } else {
    f.appendBr(from, f.attachments[t].loc);
  }
  f.setSuccs(from, succs);
  return may_leave && only != ~0u;
}

// Copies one iteration into `header`, which has no ops, and sets it to the
// header of the next one, or None after the last.
bool LoopUnroll::copyIteration(Func &f, uint32_t loop, BlockId &header) {
  for (uint32_t n : body)
    copy_of[n] = BlockId::None;
  copy_of[body[0]] = header;
  inner_headers.clear();
  BlockId next_header = BlockId::None;
  bool decided = false;
  const uint32_t copied_before = num_copied;
  for (uint32_t n : body) {
    if (copy_of[n] == BlockId::None)
      continue;
    if (n != body[0])
      copyPhis(f, n);
    OpId t = f.last(dt.rpo[n]);
    BlockId to = copy_of[n];
    auto copy_records = [&](uint32_t list) {
      f.copyRecords(f, list, f.last(to), to, [&](OpId v) { return getCopy(v); });
    };
    copy_records(f.recordsAt(dt.rpo[n]));
    for (OpId op : f.ops(dt.rpo[n]))
      if (op != t && f[op].opc != Opcode::Phi) {
        copyOp(f, op, to);
        copy_records(f.recordsAfter(op));
      }
    decided |= copyTerminator(f, loop, n, next_header);
    if (size > size_limit || num_copied > max_copied)
      return false;
  }
  for (uint32_t n : inner_headers)
    finishPhis(f, n);
  for (LiveOut v : live_outs) {
    def_blocks.push(temp, copy_of[v.block]);
    def_values.push(temp, getCopy(v.value));
  }
  // An endless loop may have nothing to copy.
  num_copied += num_copied == copied_before;
  header = next_header;
  if (header == BlockId::None)
    return true;
  if (!decided)
    return false;

  BlockId h = dt.rpo[body[0]];
  uint32_t back = li.contains(loop, f.preds(h)[1]);
  f.setPreds(header, {copyOfPred(f, h, back)});
  operands.clear();
  for (OpId op : f.phis(h))
    operands.push(temp, getCopy(f.operand(op, back)));
  uint32_t k = 0;
  for (OpId op : f.phis(h))
    copies[op] = operands[k++];
  return true;
}

// Leaves the uses of the values outside of the loop to run().
bool LoopUnroll::unroll(Func &f, uint32_t loop) {
  BlockId h = li.headerOf(loop), p = li.getPreheader(loop, f);
  if (p == BlockId::None || f.numPreds(h) != 2 || !collect(f, loop))
    return false;
  uint32_t entry = f.preds(h)[1] == p, first_block = f.numBlocks(), first_def = def_blocks.size();
  size_limit = m.functions[f.index].optimizes_size ? std::min(size, max_size) : max_size;
  const uint32_t loop_size = size;
  size = num_copied = num_fixed = 0;
  exits.clear();
  exit_values.clear();
  for (OpId op : f.phis(h))
    copies[op] = f.operand(op, entry);
  BlockId first = f.addBlock(), header = first;
  bool done = true;
  uint32_t num_iterations = 0;
  for (; done && header != BlockId::None; ++num_iterations)
    done = copyIteration(f, loop, header);
  done &= num_fixed <= std::max(max_fixed, loop_size);

  if (!done) {
    for (uint32_t b = first_block; b != f.numBlocks(); ++b)
      f.eraseBlock(BlockId(b));
    while (def_values.size() != first_def) {
      def_blocks.pop();
      def_values.pop();
    }
    return false;
  }

  for (LiveOut v : live_outs)
    repairs.push(temp, {v.value, v.block});
  for (uint32_t i = first_def; i != def_values.size(); ++i)
    if (uint32_t(def_values[i]) < is_recorded.size())
      is_recorded[def_values[i]] = true;
  unrolled.push(temp, {repairs.size(), num_iterations, first_def});
  f.removePred(h, entry);
  f.setPreds(first, {{p, 0}});
  for (Exit e : exits) {
    f.addPred(e.to, e.from, e.like);
    uint32_t k = e.values;
    for (OpId phi : f.phis(e.to))
      f.setOperand(phi, f.numPreds(e.to) - 1, exit_values[k++]);
  }
  ++stats.loop_unroll.unrolled;
  stats.loop_unroll.iterations += num_iterations;
  stats.loop_unroll.copied += size;
  return true;
}

void LoopUnroll::repairUses(Func &f) {
  repair.init(f);
  uint32_t r = 0;
  Vec<BlockId> blocks;
  Vec<OpId> values;
  for (Unrolled u : unrolled) {
    uint32_t first_repair = r, num_values = u.repairs_end - first_repair, last = ~0u;
    for (; r != u.repairs_end; ++r) {
      // The iterations in which the block of the value runs.
      bool is_new_block = std::exchange(last, repairs[r].block) != repairs[r].block;
      if (is_new_block)
        blocks.clear();
      values.clear();
      for (uint32_t i = 0; i != u.num_iterations; ++i) {
        uint32_t at = u.first_def + i * num_values + (r - first_repair);
        // Unrolling of another loop may have cut it off.
        if (def_blocks[at] == BlockId::None || dt.number[def_blocks[at]] == DomTree::none)
          continue;
        if (is_new_block)
          blocks.push(temp, def_blocks[at]);
        values.push(temp, def_values[at]);
      }
      if (is_new_block)
        repair.setBlocks(blocks);
      repair.repair(f, repairs[r].value, values);
    }
  }
}

bool LoopUnroll::run(Func &f) {
  li.require(f, dt);
  if (li.loops.empty())
    return false;
  bool changed = insertPreheaders(f, dt, li);
  Vec<bool> has_unrolled;
  Vec<bool, BlockId> is_retried;
  for (bool is_first = true;; is_first = false) {
    copies.assign(temp, f.numOps(), OpId::None);
    is_recorded.assign(temp, f.numOps(), false);
    is_invariant.assign(temp, f.numOps(), false);
    copy_of.assign(temp, dt.rpo.size(), BlockId::None);
    taken.assign(temp, dt.rpo.size(), ~0u);
    has_unrolled.assign(temp, li.loops.size(), false);
    unrolled.clear();
    repairs.clear();
    def_blocks.clear();
    def_values.clear();
    Vec<BlockId> retried;
    // From the last header to the first: a copy may use values of a loop above,
    // whose uses are repaired later. A loop around one that is gone has to wait
    // for the analyses.
    for (uint32_t loop = 0; loop != li.loops.size(); ++loop) {
      BlockId h = li.headerOf(loop);
      if (has_unrolled[loop])
        retried.push(temp, h);
      else if (!is_first && !is_retried[h])
        continue;
      else if (!unroll(f, loop))
        continue;
      if (uint32_t parent = li.loops[loop].parent; parent != LoopInfo::none)
        has_unrolled[parent] = true;
    }
    if (unrolled.empty())
      break;
    changed = true;
    dt.compute(f);
    removeUnreachable(f, dt.rpo);
    repairUses(f);
    li.require(f, dt);
    is_retried.assign(temp, f.numBlocks(), false);
    for (BlockId h : retried)
      is_retried[h] = true;
  }
  // Those of the loops that stayed.
  while (dt.number.size() != f.numBlocks())
    dt.number.push(DomTree::none);
  return changed;
}
} // namespace miniopt
