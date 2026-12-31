//===- SSARepair.cpp - Values with several definitions --------------------===//
#include "Passes/SSARepair.h"
#include <algorithm>

namespace miniopt {
void SSARepair::init(const Func &f) {
  dt.requireFrontiers(f);
  for (Vec<uint32_t> *a : {&def_for, &join_for, &phi_for, &def_at})
    a->assign(temp, dt.rpo.size(), 0);
  phi_at.assign(temp, dt.rpo.size(), OpId::None);
  blocks_stamp = value_stamp = 0;
  if (f.hasRecords())
    f.findRecordBlocks(temp, record_blocks);
}

void SSARepair::setBlocks(std::span<const BlockId> blocks) {
  ++blocks_stamp;
  for (uint32_t i = 0; i != blocks.size(); ++i) {
    uint32_t n = dt.number[blocks[i]];
    def_for[n] = blocks_stamp;
    def_at[n] = i;
    worklist.push(temp, n);
  }
  dt.visitFrontiers(temp, worklist,
                    [&](uint32_t n) { return std::exchange(join_for[n], blocks_stamp) != blocks_stamp; });
}

void SSARepair::repair(Func &f, OpId original, std::span<const OpId> values) {
  ++value_stamp;
  new_phis.clear();
  auto get_value_at = [&](uint32_t n) {
    while (def_for[n] != blocks_stamp && join_for[n] != blocks_stamp) {
      assert(n && "a use that no definition reaches");
      n = dt.idom[n];
    }
    if (def_for[n] == blocks_stamp)
      return values[def_at[n]];
    if (phi_for[n] != value_stamp) {
      BlockId b = dt.rpo[n];
      phi_for[n] = value_stamp;
      phi_at[n] = f.insertPhi(f.first(b), f[original].type, 0, f.numPreds(b));
      pending.push(temp, phi_at[n]);
      new_phis.push(temp, phi_at[n]);
    }
    return phi_at[n];
  };
  for (UseRef u : f.uses(original))
    if (OpId v = get_value_at(dt.number[blockOfUse(f, u)]); v != original)
      f.setOperand(u.user, u.n, v);
  while (!pending.empty()) {
    OpId phi = pending.pop();
    for (uint32_t i = 0; i != f[phi].numOperands(); ++i)
      f.initOperand(phi, i, get_value_at(dt.number[f.preds(f[phi].block)[i]]));
  }
  if (!f.hasRecords())
    return;
  // Debug records do not get more phis.
  f.changeRecordsOf(original, [&](uint32_t r) {
    uint32_t n = record_blocks[r] == BlockId::None ? DomTree::none : dt.number[record_blocks[r]];
    while (n != DomTree::none && n && def_for[n] != blocks_stamp && join_for[n] != blocks_stamp)
      n = dt.idom[n];
    if (n == DomTree::none)
      return OpId::None;
    if (def_for[n] == blocks_stamp)
      return values[def_at[n]];
    return join_for[n] == blocks_stamp && phi_for[n] == value_stamp ? phi_at[n] : OpId::None;
  });
  if (!new_phis.empty())
    describePhis(f, values);
}

// The variables that have one of the values have that of a new phi, if on each
// way to it they have the value that comes from there.
void SSARepair::describePhis(Func &f, std::span<const OpId> values) {
  debug_records.clear();
  for (OpId v : values)
    f.forEachRecordOf(v, [&](uint32_t i) {
      const DebugRecord &r = f.record(i);
      auto is_same = [&](const DebugRecord &x) { return x.isSameFragment(r) && x.offset == r.offset; };
      if (!r.is_erased && !r.is_address && !r.is_indirect && std::ranges::none_of(debug_records, is_same))
        debug_records.push(temp, r);
    });
  phi_records.clear();
  for (OpId phi : new_phis)
    for (DebugRecord r : debug_records) {
      BlockId b = f[phi].block;
      bool has_record = false;
      f.forEachRecord(f.recordsAt(b), [&](const DebugRecord &x) { has_record |= x.overlaps(r); });
      r.value = phi;
      if (!has_record)
        phi_records.push(temp, f.addRecord(r, OpId::None, b));
    }
  // A record may be right only if others are, in a loop also itself.
  for (bool again = true; again;) {
    again = false;
    for (uint32_t i : phi_records) {
      const DebugRecord &r = f.record(i);
      auto comes_from = [&](uint32_t pred) {
        uint32_t x = f.findRecordAtEnd(r, f.preds(f[r.value].block)[pred]);
        return x != ~0u && f.record(x).value == f.operand(r.value, pred) && f.record(x).isSameFragment(r) &&
               f.record(x).offset == r.offset && !f.record(x).is_address && !f.record(x).is_indirect;
      };
      for (uint32_t pred = 0; !r.is_erased && pred != f[r.value].numOperands(); ++pred)
        if (!comes_from(pred))
          f.record(i).is_erased = again = true;
    }
  }
}
} // namespace miniopt
