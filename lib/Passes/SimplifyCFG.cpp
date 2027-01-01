//===- SimplifyCFG.cpp - Simplify the control flow ------------------------===//
#include "Passes/Passes.h"
#include "Passes/Simplify.h"
#include <algorithm>
#include <bit>

namespace miniopt {
// Whether `b` has only phis and a terminator.
static bool isEmpty(const Func &f, BlockId b) {
  OpId before = f.prev(f.last(b));
  return before == OpId::None || f[before].opc == Opcode::Phi;
}

// Replaces the terminator by a branch to successor `i`.
void SimplifyCFG::branchTo(Func &f, BlockId b, uint32_t i) {
  f.keepSuccs(b, {&i, 1});
  OpId t = f.last(b);
  uint32_t loc = f.attachments[t].loc;
  eraseWithOperands(f, m, t);
  f.appendBr(b, loc);
}

// Replaces `op` by a constant, and folds the ops that use it: no later pass may do so.
void SimplifyCFG::replaceByConstant(Func &f, OpId op, OpId c) {
  auto replace = [&](OpId v, OpId by) {
    if (isConstant(f[by].opc))
      for (UseRef u : f.uses(v))
        if (isArithmetic(f[u.user].opc))
          worklist.push(temp, u.user);
    f.replaceAllUses(v, by);
    f.erase(v);
  };
  replace(op, c);
  while (!worklist.empty())
    if (const OpId user = worklist.pop(); f[user].opc != Opcode::Dead)
      if (const OpId v = simplify(f, m, user); v != OpId::None)
        replace(user, v);
}

// Replaces phis whose operands are all the same value or the phi itself.
bool SimplifyCFG::simplifyPhis(Func &f, BlockId b) {
  bool changed = false;
  for (OpId op : f.phis(b)) {
    OpId same = simplify(f, m, op);
    if (same == OpId::None)
      continue;
    if (isConstant(f[same].opc)) {
      replaceByConstant(f, op, same);
    } else {
      f.replaceAllUses(op, same);
      f.erase(op);
    }
    changed = true;
  }
  return changed;
}

// Replaces a switch on an extended i1, or one with a single case.
bool SimplifyCFG::switchToBranch(Func &f, BlockId b) {
  OpId t = f.last(b), cond = f.operand(t, 0);
  uint32_t ways[] = {1, 0};
  if (f[cond].opc == Opcode::ZExt && m.types[f[f.operand(cond, 0)].type].bits == 1) {
    for (uint32_t i = 0; i != 2; ++i)
      ways[i] = takenSucc(f, t, getInt(f, f[cond].type, !i));
    if (ways[0] == ways[1]) {
      branchTo(f, b, ways[0]);
      return true;
    }
    cond = f.operand(cond, 0);
  } else if (f.numSuccs(b) == 2) {
    cond = f.insert(t, Opcode::ICmp, m.getIntType(1), predFlags(Pred::EQ), {cond, f.operand(t, 1)});
  } else {
    return false;
  }
  f.keepSuccs(b, ways);
  OpId branch = f.create(Opcode::CondBr, f[t].type, 0, {&cond, 1});
  f.attachments[branch].loc = f.attachments[t].loc;
  eraseWithOperands(f, m, t);
  f.append(b, branch);
  return true;
}

// switch (x & 0xf8000000) -> switch ((x & 0xf8000000) >> 27), if a jump table
// can then replace a tree of comparisons.
bool SimplifyCFG::shiftCases(Func &f, BlockId b) {
  OpId t = f.last(b), cond = f.operand(t, 0);
  if (f[cond].opc != Opcode::And || f[f.operand(cond, 1)].opc != Opcode::ConstInt)
    return false;
  uint64_t mask = f.constBits(f.operand(cond, 1)), min = ~0ull, max = 0;
  unsigned shift = mask ? std::countr_zero(mask) : 0;
  uint32_t num_cases = f.numSuccs(b) - 1;
  if (!shift || num_cases < 4)
    return false;
  for (uint32_t i = 1; i <= num_cases; ++i) {
    uint64_t c = f.constBits(f.operand(t, i));
    if (c & ~mask)
      return false;
    min = std::min(min, c >> shift);
    max = std::max(max, c >> shift);
  }
  // LLVM's density of a jump table without optsize.
  if ((max - min) / 10 >= num_cases)
    return false;
  TypeId type = f[cond].type;
  f.setOperand(t, 0, f.insert(t, Opcode::LShr, type, 0, {cond, getInt(f, type, shift)}));
  for (uint32_t i = 1; i <= num_cases; ++i)
    f.setOperand(t, i, getInt(f, type, f.constBits(f.operand(t, i)) >> shift));
  return true;
}

bool SimplifyCFG::foldTerminator(Func &f, BlockId b) {
  OpId t = f.last(b);
  Opcode opc = f[t].opc;
  if (opc != Opcode::CondBr && opc != Opcode::Switch)
    return false;
  OpId cond = f.operand(t, 0);
  BlockRange succs = f.succs(b);
  if (f[cond].opc == Opcode::ConstInt) {
    branchTo(f, b, takenSucc(f, t, cond));
    return true;
  }
  if (std::ranges::all_of(succs, [&](BlockId s) { return s == succs[0]; })) {
    branchTo(f, b, 0);
    return true;
  }
  // An edge to a block that is unreachable is never taken.
  auto is_unreachable = [&](BlockId s) { return f[f.last(s)].opc == Opcode::Unreachable && isEmpty(f, s); };
  if (opc == Opcode::CondBr) {
    for (uint32_t i = 0; i != 2; ++i)
      if (is_unreachable(succs[i])) {
        branchTo(f, b, !i);
        return true;
      }
    return false;
  }
  bool changed = false;
  for (uint32_t i = f.numSuccs(b); --i;) {
    if (f.succs(b)[i] != f.succs(b)[0] && !is_unreachable(f.succs(b)[i]))
      continue;
    // Drop the case.
    f.removeCase(b, i);
    f.attachments[t].meta = 0; // Its branch weights.
    changed = true;
  }
  if (f.numSuccs(b) != 1)
    return switchToBranch(f, b) || shiftCases(f, b) || changed;
  branchTo(f, b, 0);
  return true;
}

// Appends the only successor of `b` if it has no other predecessor.
bool SimplifyCFG::mergeSuccessor(Func &f, BlockId b) {
  if (f[f.last(b)].opc != Opcode::Br)
    return false;
  BlockId s = f.succs(b)[0];
  if (f.numPreds(s) != 1 || s == b)
    return false;
  simplifyPhis(f, s); // Leaves none.
  f.mergeSuccessor(b);
  return true;
}

// Lets the predecessors of a block that only branches go to its successor. It
// has none if the branch that was folded last was its own.
bool SimplifyCFG::skipEmptyBlock(Func &f, BlockId b) {
  OpId t = f.last(b);
  if (!f.numPreds(b) || b == BlockId(0) || f[t].opc != Opcode::Br || !isEmpty(f, b) || f.attachments[t].meta)
    return false;
  BlockId s = f.succs(b)[0];
  if (s == b)
    return false;
  bool succ_has_phis = f[f.first(s)].opc == Opcode::Phi;
  // The phis of b must only feed those of s, on this edge.
  uint32_t k = f.predIndex(b, 0);
  for (OpId op : f.phis(b))
    for (UseRef u : f.uses(op))
      if (!f.isPhiOf(u.user, s) || u.n != k)
        return false;
  // A block cannot reach s twice with different values.
  if (succ_has_phis)
    for (BlockId p : f.preds(b))
      if (BlockRange succs = f.succs(p); contains(succs, s))
        return false;

  f.forgetRecords(b, s);
  f.bypassPred(s, k);
  f.eraseBlock(b);
  return true;
}

void SimplifyCFG::findHeaders(const Func &f, const Vec<BlockId> &order) {
  Vec<bool, BlockId> &before = is_header; // While the walk has not reached it.
  before.assign(temp, f.numBlocks(), true);
  Vec<BlockId> headers;
  for (BlockId b : order) {
    before[b] = false;
    for (BlockId s : f.succs(b))
      if (!before[s])
        headers.push(temp, s);
  }
  is_header.assign(temp, f.numBlocks(), false);
  for (BlockId b : headers)
    is_header[b] = true;
}

static bool hasOnlyPred(const Func &f, BlockId s, BlockId b) { return f.numPreds(s) == 1 && f.preds(s)[0] == b; }

// Whether the phis of `b` are only read in b, on its edges, or in a successor
// that has no other predecessor.
bool SimplifyCFG::phisStayLocal(const Func &f, BlockId b) const {
  BlockRange succs = f.succs(b);
  for (OpId op : f.phis(b))
    for (UseRef u : f.uses(op)) {
      BlockId in = blockOfUse(f, u);
      if (in != b && !(contains(succs, in) && hasOnlyPred(f, in, b)))
        return false;
    }
  return true;
}

// `b` only branches on one of its phis. Lets the predecessors for which that
// is a constant go to the successor that it selects, and those that only jump to
// `b` branch themselves.
bool SimplifyCFG::skipBranchOnPhi(Func &f, BlockId b) {
  OpId t = f.last(b), cond = f[t].opc == Opcode::CondBr && isEmpty(f, b) ? f.operand(t, 0) : OpId::None;
  // A second way into a loop would make it irreducible.
  if (cond == OpId::None || !f.isPhiOf(cond, b) || is_header[b] || !phisStayLocal(f, b))
    return false;

  auto read_through_phis = [&](BlockId s) {
    if (hasOnlyPred(f, s, b))
      for (OpId op : f.phis(b))
        readThroughPhi(f, op, s, [&](UseRef u) { return blockOfUse(f, u) == s; });
  };
  bool changed = false;
  for (uint32_t i = f.numPreds(b); i--;) {
    OpId value = f.operand(cond, i);
    if (f[value].opc != Opcode::ConstInt)
      continue;
    uint32_t way = !f.constBits(value);
    BlockId p = f.preds(b)[i], s = f.succs(b)[way];
    if (s == b)
      continue;
    read_through_phis(s);
    auto value_from_p = [&](OpId v) { return f.valueFrom(v, b, i); };
    uint32_t of_b = f.predIndex(b, way);
    // A block cannot reach s twice with different values.
    bool differ = false;
    for (uint32_t j = 0; j != f.numSuccs(p); ++j)
      if (f.succs(p)[j] == s)
        for (OpId op : f.phis(s))
          differ |= f.operand(op, f.predIndex(p, j)) != value_from_p(f.operand(op, of_b));
    if (differ)
      continue;

    f.forgetRecords(b, s, /*is_erased=*/false);
    f.addPred(s, f.predEdge(b, i), of_b, value_from_p);
    f.removePred(b, i);
    changed = true;
  }
  // The last predecessor needs no copy: `b` can be merged into it.
  for (uint32_t i = f.numPreds(b); i-- && f.numPreds(b) > 1;) {
    const BlockId p = f.preds(b)[i], succs[] = {f.succs(b)[0], f.succs(b)[1]};
    if (f[f.last(p)].opc != Opcode::Br)
      continue;
    const OpId value = f.operand(cond, i), copy = f.create(Opcode::CondBr, f[t].type, 0, {&value, 1}, f[t].extra);
    f.attachments[copy] = f.attachments[t];
    f.erase(f.last(p));
    f.append(p, copy);
    f.setSuccs(p, succs);
    for (uint32_t j = 0; j != 2; ++j) {
      read_through_phis(succs[j]);
      f.forgetRecords(b, succs[j], /*is_erased=*/false);
      f.addPred(succs[j], {p, j}, f.predIndex(b, j), [&](OpId v) { return f.valueFrom(v, b, i); });
    }
    f.removePred(b, i);
    changed = true;
  }
  return changed;
}

// The last write to memory in `b` or, if it has none, in the only blocks before
// it, if that is a store to where `store` writes, which is then known to be
// writable. Else None.
static OpId findLastStore(const Func &f, const ModuleInfo &m, BlockId b, OpId store) {
  // LLVM's MaxNumInstToLookAt.
  unsigned budget = 9;
  for (OpId op = f.last(b); budget--; op = f.prev(op)) {
    while (op == OpId::None) {
      if (f.numPreds(b) != 1)
        return OpId::None;
      b = f.preds(b)[0];
      op = f.last(b);
    }
    const Op &def = f[op];
    if (isCall(def.opc) && m.calls[def.extra].writes)
      break;
    if (def.opc == Opcode::Store)
      return f.operand(op, 1) == f.operand(store, 1) && f[f.operand(op, 0)].type == f[f.operand(store, 0)].type &&
                     (def.flags & AlignMask) >= (f[store].flags & AlignMask) && !(def.flags & Volatile)
                 ? op
                 : OpId::None;
  }
  return OpId::None;
}

// Whether `b` runs only between `pred` and `succ`, and its ops may run
// whenever `pred` does, except for one `store`.
bool SimplifyCFG::canSpeculate(Func &f, BlockId b, BlockId pred, BlockId succ, unsigned &budget, OpId &store) {
  if (!hasOnlyPred(f, b, pred) || f.numSuccs(b) != 1 || f.succs(b)[0] != succ || f[f.last(b)].opc != Opcode::Br)
    return false;
  for (OpId op = f.first(b); op != f.last(b); op = f.next(op)) {
    if (f[op].opc == Opcode::Store && !(f[op].flags & Volatile) && store == OpId::None)
      store = op;
    else if (f[op].opc == Opcode::Call || !isSpeculatable(f, m, op) || !budget--)
      return false;
  }
  return true;
}

// `b` branches on a condition, and one or both ways lead over a cheap block
// to the same successor.
bool SimplifyCFG::foldToSelect(Func &f, BlockId b) {
  OpId t = f.last(b);
  if (f[t].opc != Opcode::CondBr)
    return false;
  // A select has to wait for its condition, which costs more than a branch that is predicted. The limit of 99 % is
  // LLVM's.
  if (const uint32_t p = f[t].extra; p && std::max(p, invertProbability(p)) > certain / 100 * 99)
    return false;
  BlockId way[2] = {f.succs(b)[0], f.succs(b)[1]};
  if (way[0] == way[1] || way[0] == b || way[1] == b)
    return false;
  // LLVM's TwoEntryPHINodeFoldingThreshold.
  unsigned budget = 4;
  auto only_succ = [&](BlockId x) { return f.numSuccs(x) == 1 ? f.succs(x)[0] : BlockId::None; };
  BlockId s;
  bool runs[2] = {false, false};
  if (only_succ(way[0]) == way[1])
    s = way[1], runs[0] = true;
  else if (only_succ(way[1]) == way[0])
    s = way[0], runs[1] = true;
  else if (s = only_succ(way[0]); s != BlockId::None && s == only_succ(way[1]))
    runs[0] = runs[1] = true;
  else
    return false;
  if (s == b)
    return false;
  uint32_t index[2];
  OpId store = OpId::None, last_store = OpId::None;
  for (uint32_t i = 0; i != 2; ++i) {
    if (runs[i] && !canSpeculate(f, way[i], b, s, budget, store))
      return false;
    index[i] = runs[i] ? f.predIndex(way[i], 0) : f.predIndex(b, i);
  }
  if (store != OpId::None && (last_store = findLastStore(f, m, b, store)) == OpId::None)
    return false;

  for (uint32_t i = 0; i != 2; ++i)
    if (runs[i])
      f.forgetRecords(way[i], s);
  bool is_store_true = store != OpId::None && f[store].block == way[0];
  for (uint32_t i = 0; i != 2; ++i)
    while (runs[i] && f.first(way[i]) != f.last(way[i])) {
      const OpId op = f.first(way[i]);
      // A debugger must not show a line of the way that is not taken.
      f.attachments[op].loc =
          op == store ? f.mergeLocs(f.attachments[t].loc, f.attachments[op].loc) : f.attachments[t].loc;
      f.moveBefore(t, op);
    }
  OpId cond = f.operand(t, 0);
  auto select = [&](OpId before, unsigned flags, OpId x, OpId y) {
    if (x == y)
      return x;
    OpId op = f.insert(before, Opcode::Select, f[x].type, flags, {cond, x, y});
    f.attachments[op].loc = f.attachments[t].loc;
    return op;
  };
  for (OpId op : f.phis(s))
    f.setOperand(op, index[0], select(t, f[op].flags, f.operand(op, index[0]), f.operand(op, index[1])));
  if (store != OpId::None) {
    // It always runs now, and writes what the memory has if the condition says so.
    OpId x = f.operand(store, 0), y = f.operand(last_store, 0);
    f.setOperand(store, 0, is_store_true ? select(store, 0, x, y) : select(store, 0, y, x));
    if (f[last_store].extra != f[store].extra)
      f[store].extra = 0;
    if (f.attachments[last_store].meta != f.attachments[store].meta)
      f.attachments[store].meta = 0;
    bool is_read = f[last_store].block != b;
    for (OpId op = f.next(last_store); !is_read && op != store; op = f.next(op))
      is_read |= f[op].opc == Opcode::Load || f[op].opc == Opcode::Call;
    if (!is_read) {
      recordLostStore(f, m, last_store);
      f.erase(last_store);
    }
  }
  // Keep the edge of way 0, which now comes from b.
  f.setPred(s, index[0], {b, 0});
  if (runs[1])
    f.removePred(s, index[1]);
  const uint32_t kept = 0;
  f.keepSuccs(b, {&kept, 1});
  for (uint32_t i = 0; i != 2; ++i)
    if (runs[i])
      f.eraseBlock(way[i]);
  uint32_t loc = f.attachments[t].loc;
  f.erase(t);
  f.appendBr(b, loc);
  return true;
}

// Whether `p` and `q` are the same address, maybe computed twice.
static bool isSameAddress(const Func &f, OpId p, OpId q) {
  return p == q || (f[p].opc == Opcode::GEP && f[q].opc == Opcode::GEP && f[p].extra == f[q].extra &&
                    f.operand(p, 0) == f.operand(q, 0) && f.operand(p, 1) == f.operand(q, 1));
}

// Replaces stores to one place at the ends of all predecessors of `b` by one
// in `b`.
bool SimplifyCFG::sinkStore(Func &f, BlockId b) {
  uint32_t num_preds = f.numPreds(b);
  if (num_preds < 2 || is_header[b])
    return false;
  auto last_store = [&](uint32_t i) { return f.prev(f.last(f.preds(b)[i])); };
  OpId first = last_store(0);
  bool is_same = true;
  for (uint32_t i = 0; i != num_preds; ++i) {
    OpId op = last_store(i);
    if (f[f.last(f.preds(b)[i])].opc != Opcode::Br || op == OpId::None || f[op].opc != Opcode::Store ||
        (f[op].flags & Volatile) || f[f.operand(op, 0)].type != f[f.operand(first, 0)].type ||
        !isSameAddress(f, f.operand(op, 1), f.operand(first, 1)))
      return false;
    is_same &= f.operand(op, 0) == f.operand(first, 0);
  }
  // Two values may become a select. More of them only move to a register before the jump.
  if (num_preds > 2 && !is_same)
    return false;
  OpId phi = f.createPhi(f[f.operand(first, 0)].type, 0, num_preds), address = f.operand(first, 1);
  unsigned align = f[first].flags;
  bool is_one = true;
  for (uint32_t i = 0; i != num_preds; ++i) {
    OpId op = last_store(i);
    f.initOperand(phi, i, f.operand(op, 0));
    align = std::min(align, unsigned(f[op].flags));
    is_one &= f.operand(op, 1) == address;
    f.attachments[first].loc = f.mergeLocs(f.attachments[first].loc, f.attachments[op].loc);
    if (f[op].extra != f[first].extra)
      f[first].extra = 0;
    if (f.attachments[op].meta != f.attachments[first].meta)
      f.attachments[first].meta = 0;
  }
  OpId pos = firstNonPhi(f, b);
  f.attachments[phi].loc = f.attachments[first].loc;
  f.insertBefore(pos, phi);
  if (!is_one) {
    const OpId operands[] = {f.operand(address, 0), f.operand(address, 1)};
    address = f.create(Opcode::GEP, f[address].type, 0, operands, f[address].extra);
    f.attachments[address].loc = f.attachments[first].loc;
    f.insertBefore(pos, address);
  }
  for (uint32_t i = 0; i != num_preds; ++i)
    if (OpId op = last_store(i); op != first)
      eraseWithOperands(f, m, op);
  f.moveBefore(pos, first);
  f[first].flags = align;
  f.setOperand(first, 0, phi);
  f.setOperand(first, 1, address);
  return true;
}

bool SimplifyCFG::run(Func &f) {
  bool any = false;
  for (bool changed = true; changed; any |= changed) {
    changed = false;
    bool is_known = !any && dt.of == &f;
    const Vec<BlockId> &order = is_known ? dt.rpo : rpo;
    if (!is_known) {
      computeRPO(f, temp, rpo);
      removeUnreachable(f, rpo);
    }
    findHeaders(f, order);
    for (BlockId b : order) {
      // Merged or skipped, or its only predecessor no longer branches here.
      if (f.first(b) == OpId::None || (b != BlockId(0) && !f.numPreds(b)))
        continue;
      while (sinkStore(f, b))
        changed = true;
      changed |= simplifyPhis(f, b);
      for (bool again = true; again; changed |= again)
        again = foldTerminator(f, b) || foldToSelect(f, b) || mergeSuccessor(f, b);
      changed |= skipEmptyBlock(f, b) || skipBranchOnPhi(f, b);
    }
  }
  if (any) {
    dt.of = nullptr;
    f.removeDead(m);
  }
  return any;
}
} // namespace miniopt
