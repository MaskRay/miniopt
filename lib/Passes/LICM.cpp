//===- LICM.cpp - Loop-invariant code motion ------------------------------===//
#include "Passes/Passes.h"

namespace miniopt {
bool LICM::blockMayStop(const Func &f, uint32_t block) {
  uint8_t &known = stops[block];
  if (!known) {
    known = 1;
    for (OpId op : f.ops(dt.rpo[block]))
      if (mayStop(m, f[op])) {
        known = 2;
        break;
      }
  }
  return known == 2;
}

// Whether the innermost loop around `block` gets there in its first
// iteration.
bool LICM::isAlwaysReached(const Func &f, uint32_t block) {
  uint32_t header = li.loops[li.loop_of[block]].header;
  if (block == header)
    return true;
  if (reached[block])
    return reached[block] == 2;
  reached[block] = 1;
  // The blocks on the ways from the header.
  visited.clear();
  auto visit = [&](uint32_t n) {
    if (n != block && visited_for[n] != block) {
      visited_for[n] = block;
      visited.push(temp, n);
    }
  };
  visit(header);
  for (BlockId p : f.preds(dt.rpo[block]))
    visit(dt.number[p]);
  for (uint32_t i = 0; i != visited.size(); ++i) {
    uint32_t n = visited[i];
    if (blockMayStop(f, n))
      return false;
    if (n != header)
      for (BlockId p : f.preds(dt.rpo[n]))
        visit(dt.number[p]);
  }
  for (uint32_t n : visited)
    for (BlockId s : f.succs(dt.rpo[n])) {
      uint32_t t = dt.number[s];
      if (t == header || (t != block && visited_for[t] != block))
        return false;
    }
  reached[block] = 2;
  return true;
}

// `state`: the memory before `op`. `stopped`: an op before it in the block
// may stop.
bool LICM::hoist(Func &f, OpId op, uint32_t block, uint32_t state, bool stopped) {
  Op &def = f[op];
  bool reads = false, can_speculate = isSpeculatable(f, m, op);
  if (def.opc == Opcode::Load) {
    if (def.flags & Volatile)
      return false;
    reads = true;
  } else if (def.opc == Opcode::Call) {
    if (!m.calls[def.extra].isPure() || m.calls[def.extra].may_unwind)
      return false;
    reads = m.calls[def.extra].reads;
  } else if (!isArithmetic(def.opc)) {
    return false;
  }

  uint32_t loop = li.loop_of[block];
  if (!li.isInvariant(loop, f, op))
    return false;
  MemoryRef ref{};
  if (def.opc == Opcode::Load) {
    ref = aa.getRef(op);
    state = mssa.findClobber(state, ref);
  }

  // Facts that hold only where the op was.
  bool has_facts = f.attachments[op].meta || (def.opc == Opcode::Load && def.extra);
  bool always_runs = true;
  BlockId to = BlockId::None;
  for (; loop != LoopInfo::none; loop = li.loops[loop].parent) {
    if (preheaders[loop] == BlockId::None || !li.isInvariant(loop, f, op) ||
        (reads && li.contains(loop, mssa.blockOf(state))))
      break;
    if (def.opc == Opcode::Load)
      can_speculate = aa.isDereferenceable(ref, def.flags & AlignMask, preheaders[loop]);
    if (always_runs && (!can_speculate || has_facts))
      always_runs = !stopped && isAlwaysReached(f, block);
    if (!can_speculate && !always_runs)
      break;
    to = preheaders[loop];
    block = dt.number[to];
    stopped = blockMayStop(f, block);
  }
  if (to == BlockId::None)
    return false;
  if (has_facts && !always_runs) {
    f.attachments[op].meta = 0;
    if (def.opc == Opcode::Load)
      def.extra = 0;
  }
  f.attachments[op].loc = 0;
  f.moveBefore(f.last(to), op);
  ++stats.licm.hoisted;
  stats.licm.loads += def.opc == Opcode::Load;
  return true;
}

bool LICM::run(Func &f) {
  li.require(f, dt);
  if (li.loops.empty())
    return false;
  bool changed = insertPreheaders(f, dt, li);
  preheaders.clear();
  for (uint32_t loop = 0; loop != li.loops.size(); ++loop)
    preheaders.push(temp, li.getPreheader(loop, f));
  aa.init(f);
  mssa.compute(f, dt, aa);
  stops.assign(temp, dt.rpo.size(), 0);
  reached.assign(temp, dt.rpo.size(), 0);
  visited_for.assign(temp, dt.rpo.size(), ~0u);

  // Definitions come before uses, so operands are in their final place.
  for (uint32_t i = 0; i != dt.rpo.size(); ++i) {
    if (li.loop_of[i] == LoopInfo::none)
      continue;
    uint32_t state = mssa.stateAt(i);
    bool stopped = false;
    for (OpId op : f.ops(dt.rpo[i])) {
      if (hoist(f, op, i, state, stopped)) {
        changed = true;
        continue;
      }
      if (aa.isClobber(f[op]))
        state = uint32_t(op);
      stopped |= mayStop(m, f[op]);
    }
  }
  return changed;
}
} // namespace miniopt
