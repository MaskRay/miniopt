//===- SSARepair.h - Values with several definitions -----------*- C++ -*-===//
#pragma once

#include "IR/DomTree.h"

namespace miniopt {
// After a pass has copied the definition of a value: lets each use have the
// definition that reaches it, or a new phi.
class SSARepair {
  DomTree &dt;
  Temp &temp;
  Vec<uint32_t> worklist;
  // By block: the last call of setBlocks(), or value of repair(), that changed
  // the entry.
  Vec<uint32_t> def_for, join_for, phi_for;
  // Index in the blocks of setBlocks().
  Vec<uint32_t> def_at;
  Vec<OpId> phi_at, pending;
  // The phis that repair() has inserted for the current value.
  Vec<OpId> new_phis;
  Vec<DebugRecord> debug_records;
  Vec<uint32_t> phi_records;
  // By debug record.
  Vec<BlockId> record_blocks;
  uint32_t blocks_stamp = 0, value_stamp = 0;

  void describePhis(Func &f, std::span<const OpId> values);

public:
  SSARepair(DomTree &dt, Temp &temp) : dt(dt), temp(temp) {}
  // After `dt` was computed.
  void init(const Func &f);
  // The blocks with a definition of each value that follows.
  void setBlocks(std::span<const BlockId> blocks);
  // Every use of `original` is dominated by the blocks together. values[n] is
  // its value at the end of blocks[n].
  void repair(Func &f, OpId original, std::span<const OpId> values);
};
} // namespace miniopt
