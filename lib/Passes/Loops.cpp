//===- Loops.cpp - Natural loops ------------------------------------------===//
#include "Passes/Loops.h"

namespace miniopt {
void LoopInfo::require(Func &f, DomTree &tree) {
  tree.require(f);
  if (tree.has_loops)
    return;
  tree.has_loops = true;
  dt = &tree;
  loops.clear();
  loop_of.assign(dt->rpo.size(), none);
  // The header of an inner loop comes after that of the outer loop.
  for (uint32_t h = dt->rpo.size(); h--;) {
    auto add_preds = [&](uint32_t block) {
      for (BlockId p : f.preds(dt->rpo[block]))
        // Cheaper, and enough for most edges.
        if (uint32_t n = dt->number[p]; n >= h && dt->dominates(h, n))
          worklist.push(n);
    };
    add_preds(h);
    if (worklist.empty())
      continue;
    uint32_t loop = loops.push({h, none, h + 1});
    while (!worklist.empty()) {
      uint32_t n = worklist.pop(), k = loop_of[n];
      if (k == none) {
        loop_of[n] = loop;
        if (n != h)
          add_preds(n);
        continue;
      }
      while (k != loop && loops[k].parent != none)
        k = loops[k].parent;
      if (k == loop)
        continue;
      loops[k].parent = loop;
      add_preds(loops[k].header);
    }
    loop_of[h] = loop;
  }
  for (uint32_t i = 0; i != loop_of.size(); ++i)
    if (loop_of[i] != none)
      loops[loop_of[i]].end = i + 1;
  // An inner loop comes before the outer one.
  for (const Loop &x : loops)
    if (x.parent != none)
      loops[x.parent].end = std::max(loops[x.parent].end, x.end);
}

BlockId LoopInfo::getPreheader(uint32_t loop, const Func &f) const {
  uint32_t h = loops[loop].header;
  BlockId found = BlockId::None;
  for (BlockId p : f.preds(dt->rpo[h])) {
    if (dt->dominates(h, dt->number[p]))
      continue;
    if (found != BlockId::None || f.numSuccs(p) != 1)
      return BlockId::None;
    found = p;
  }
  return found;
}

bool insertPreheaders(Func &f, DomTree &dt, LoopInfo &li) {
  uint32_t num_blocks = f.numBlocks();
  for (uint32_t loop = 0; loop != li.loops.size(); ++loop) {
    uint32_t h = li.loops[loop].header;
    BlockId b = dt.rpo[h];
    // No other loop has this header, so its predecessors all have numbers.
    if (f[firstNonPhi(f, b)].opc != Opcode::LandingPad && li.getPreheader(loop, f) == BlockId::None)
      f.splitPreds(b, [&](uint32_t i) { return !dt.dominates(h, dt.number[f.preds(b)[i]]); });
  }
  if (f.numBlocks() == num_blocks)
    return false;
  dt.compute(f);
  li.require(f, dt);
  return true;
}

bool findInduction(const Func &f, const ModuleInfo &m, OpId phi, uint32_t entry, Induction &i,
                   std::span<const OpId> ones) {
  OpId next = f.operand(phi, !entry);
  const Op &def = f[next];
  if ((def.opc != Opcode::Add && def.opc != Opcode::GEP) || f.operand(next, 0) != phi)
    return false;
  OpId by = f.operand(next, 1);
  uint64_t step = 1;
  if (f[by].opc == Opcode::ConstInt)
    step = signExtend(f.constBits(by), m.types[f[by].type].bits);
  else if (!contains(ones, by))
    return false;
  if (def.opc == Opcode::GEP)
    step *= def.extra;
  i = {phi, next, f.operand(phi, entry), int64_t(step)};
  return step != 0;
}

bool findCounter(const Func &f, const ModuleInfo &m, BlockId header, BlockId latch, Counter &c,
                 std::span<const OpId> ones) {
  OpId t = f.last(latch);
  if (f[t].opc != Opcode::CondBr || f[f.operand(t, 0)].opc != Opcode::ICmp || f.numPreds(header) != 2)
    return false;
  OpId cond = f.operand(t, 0), x;
  Pred p = getPred(f[cond]);
  if (f.succs(latch)[0] != header)
    p = invertPred(p);
  const uint32_t entry = f.preds(header)[0] == latch;
  bool is_narrow, fits;
  auto find_value = [&](OpId v) {
    x = v;
    // Widening a counter leaves this.
    is_narrow = f[x].opc == Opcode::Trunc, fits = is_narrow && f[x].flags & NSW;
    if (is_narrow)
      x = f.operand(x, 0);
    OpId phi = f[x].opc == Opcode::Add || f[x].opc == Opcode::GEP ? f.operand(x, 0) : x;
    return f.isPhiOf(phi, header) && findInduction(f, m, phi, entry, c, ones) && (x == c.phi || x == c.next);
  };
  auto find = [&](uint32_t operand) {
    const OpId v = f.operand(cond, operand);
    c.offset = OpId::None;
    if (find_value(v))
      return true;
    // i + 1 + offset <= bound
    for (uint32_t i = 0; i != 2 && f[v].opc == Opcode::Add; ++i)
      if (find_value(f.operand(v, i)) && (c.step == 1 || c.step == -1) && f[c.next].opc == Opcode::Add) {
        c.offset = f.operand(v, !i);
        return true;
      }
    return false;
  };
  c.bound = f.operand(cond, 1);
  if (!find(0)) {
    if (!find(1))
      return false;
    c.bound = f.operand(cond, 0);
    p = swapPred(p);
  }
  c.pred = p;
  c.tests_next = x == c.next;
  const Op &next = f[c.next];
  bool is_unit = c.step == 1 || c.step == -1;
  // An address does not leave its object.
  bool is_ptr = next.opc == Opcode::GEP, in_object = is_ptr && next.flags & InBounds;
  switch (p) {
  case Pred::NE:
    return is_unit || in_object;
  case Pred::ULT:
  case Pred::ULE:
    return c.step > 0 && (is_unit || in_object || (next.flags & NUW && !is_narrow));
  case Pred::SLT:
  case Pred::SLE:
    return c.step > 0 && !is_ptr && (is_unit || (next.flags & NSW && fits == is_narrow));
  case Pred::UGT:
  case Pred::UGE:
    return c.step == -1 || (c.step < 0 && in_object);
  case Pred::SGT:
  case Pred::SGE:
    return c.step < 0 && !is_ptr && (is_unit || (next.flags & NSW && fits == is_narrow));
  default:
    return false;
  }
}

void insertExits(Func &f, const DomTree &dt, const LoopInfo &li, uint32_t loop, Vec<BlockId> &exits) {
  auto in_loop = [&](BlockId b) { return li.contains(loop, b); };
  exits.clear();
  for (uint32_t i = li.loops[loop].header; i != li.loops[loop].end; ++i) {
    if (!li.contains(loop, i))
      continue;
    for (uint32_t j = 0; j != f.numSuccs(dt.rpo[i]); ++j) {
      BlockId s = f.succs(dt.rpo[i])[j];
      if (in_loop(s) || contains(exits, s))
        continue;
      exits.push(f.temp(), std::ranges::all_of(f.preds(s), in_loop) ? s : f.splitPreds(s, [&](uint32_t k) {
        return in_loop(f.preds(s)[k]);
      }));
    }
  }
}
} // namespace miniopt
