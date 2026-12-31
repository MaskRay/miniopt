//===- LICM.cpp - Loop-invariant code motion on LLVM IR -------------------===//
#include "Passes.h"

namespace arm {
bool LICM::mayStop(const Instruction *i) const {
  if (auto *cb = dyn_cast<CallBase>(i))
    return calls.get(*cb).mayStop(isa<InvokeInst>(cb));
  return isa<LoadInst, StoreInst, AtomicRMWInst, AtomicCmpXchgInst>(i) && i->isVolatile();
}

bool LICM::blockMayStop(uint32_t block) {
  uint8_t &known = stops[block];
  if (!known) {
    known = 1;
    for (Instruction &i : *dt.rpo[block])
      if (mayStop(&i)) {
        known = 2;
        break;
      }
  }
  return known == 2;
}

bool LICM::isAlwaysReached(uint32_t block) {
  uint32_t header = li.loops[li.loop_of[block]].header;
  if (block == header)
    return true;
  if (reached[block])
    return reached[block] == 2;
  reached[block] = 1;
  visited.clear();
  auto visit = [&](uint32_t n) {
    if (n != block && visited_for[n] != block) {
      visited_for[n] = block;
      visited.push(n);
    }
  };
  visit(header);
  for (uint32_t p : dt.preds(block))
    visit(p);
  for (size_t i = 0; i != visited.size(); ++i) {
    uint32_t n = visited[i];
    if (blockMayStop(n))
      return false;
    if (n != header)
      for (uint32_t p : dt.preds(n))
        visit(p);
  }
  for (uint32_t n : visited)
    for (uint32_t t : dt.succs(n))
      if (t == header || (t != block && visited_for[t] != block))
        return false;
  reached[block] = 2;
  return true;
}

bool LICM::isDefinedIn(uintptr_t state, uint32_t loop) const {
  if (state == MemorySSA::entry)
    return false;
  return li.contains(loop, MemorySSA::isPhi(state) ? MemorySSA::phiBlock(state)
                                                   : dt.number(reinterpret_cast<Instruction *>(state)));
}

bool LICM::hoist(Instruction *i, uint32_t block, uintptr_t state, bool stopped) {
  bool reads = false, can_speculate = isSpeculatable(calls, i);
  auto *load = dyn_cast<LoadInst>(i);
  if (load) {
    if (!load->isSimple())
      return false;
    reads = true;
  } else if (auto *ci = dyn_cast<CallInst>(i)) {
    const miniopt::CallInfo &info = calls.get(*ci);
    if (!info.isPure())
      return false;
    reads = info.reads;
  } else if (!can_speculate && !i->isIntDivRem()) {
    return false;
  }

  uint32_t loop = li.loop_of[block];
  auto is_invariant = [&](uint32_t loop) {
    for (Value *v : i->operand_values())
      if (auto *def = dyn_cast<Instruction>(v))
        if (li.contains(loop, dt.number(def)))
          return false;
    return true;
  };
  if (!is_invariant(loop))
    return false;
  MemoryRef ref{};
  if (load) {
    ref = aa.getRef(i);
    state = mssa.findClobber(state, ref);
  }

  bool has_facts = load ? i->hasMetadataOtherThanDebugLoc() : hasFacts(i);
  bool always_runs = true;
  BasicBlock *to = nullptr;
  for (; loop != LoopInfo::none; loop = li.loops[loop].parent) {
    if (!preheaders[loop] || !is_invariant(loop) || (reads && isDefinedIn(state, loop)))
      break;
    if (load)
      can_speculate = aa.isDereferenceable(ref, load->getAlign(), preheaders[loop]);
    if (always_runs && (!can_speculate || has_facts))
      always_runs = !stopped && isAlwaysReached(block);
    if (!can_speculate && !always_runs)
      break;
    to = preheaders[loop];
    block = dt.number(to);
    stopped = blockMayStop(block);
  }
  if (!to)
    return false;
  if (has_facts && !always_runs)
    i->dropUnknownNonDebugMetadata();
  i->setDebugLoc(DebugLoc());
  i->moveBefore(to->getTerminator()->getIterator());
  ++stats.hoisted;
  stats.loads += load != nullptr;
  return true;
}

bool LICM::run(Function &f) {
  dt.require(f);
  li.compute(dt);
  if (li.loops.empty())
    return false;
  bool changed = insertPreheaders(f, dt, li);
  if (changed) {
    dt.compute(f);
    li.compute(dt);
  }
  preheaders.clear();
  for (uint32_t loop = 0; loop != li.loops.size(); ++loop)
    preheaders.push(getPreheader(dt, li, loop));
  aa.init(f);
  mssa.compute(dt, aa);
  stops.assign(dt.rpo.size(), 0);
  reached.assign(dt.rpo.size(), 0);
  visited_for.assign(dt.rpo.size(), ~0u);

  for (uint32_t j = 0; j != dt.rpo.size(); ++j) {
    if (li.loop_of[j] == LoopInfo::none)
      continue;
    uintptr_t state = mssa.stateAt(j);
    bool stopped = false;
    for (Instruction &i : make_early_inc_range(*dt.rpo[j])) {
      if (hoist(&i, j, state, stopped)) {
        changed = true;
        continue;
      }
      if (aa.isClobber(&i))
        state = uintptr_t(&i);
      stopped |= mayStop(&i);
    }
  }
  return changed;
}
} // namespace arm
