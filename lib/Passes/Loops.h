//===- Loops.h - Natural loops ---------------------------------*- C++ -*-===//
#pragma once

#include "IR/DomTree.h"
#include "Passes/Simplify.h"
#include <algorithm>

namespace miniopt {
// Blocks are numbers of the dominator tree. An inner loop has a smaller index
// than the loops around it.
class LoopInfo {
public:
  static constexpr uint32_t none = ~0u;
  struct Loop {
    uint32_t header, parent;
    // 1 more than the last block, which may be in an inner loop.
    uint32_t end;
  };
  OwnedVec<Loop> loops;
  // The innermost loop of a block.
  OwnedVec<uint32_t> loop_of;

  // Computes `dt`, to which this object belongs, and the loops if they are out of
  // date.
  void require(Func &f, DomTree &dt);
  BlockId headerOf(uint32_t loop) const { return dt->rpo[loops[loop].header]; }
  bool contains(uint32_t loop, uint32_t block) const {
    uint32_t k = loop_of[block];
    while (k < loop)
      k = loops[k].parent;
    return k == loop;
  }
  // False for a block that is newer than the tree.
  bool contains(uint32_t loop, BlockId b) const {
    return uint32_t(b) < dt->number.size() && contains(loop, dt->number[b]);
  }
  bool contains(uint32_t loop, const Func &f, OpId v) const {
    return f[v].block != BlockId::None && contains(loop, dt->number[f[v].block]);
  }
  // Whether no operand of `op` changes in the loop.
  bool isInvariant(uint32_t loop, const Func &f, OpId op) const {
    return std::ranges::none_of(f.operands(op), [&](OpId v) { return contains(loop, f, v); });
  }
  // The block that insertPreheaders() made or found, or None.
  BlockId getPreheader(uint32_t loop, const Func &f) const;

private:
  const DomTree *dt = nullptr;
  OwnedVec<uint32_t> worklist;
};

// Gives each loop header one predecessor outside of the loop, which has no
// other successor. Not possible if the header is a landing pad. Returns
// whether there are new blocks, for which it computes the analyses again.
bool insertPreheaders(Func &f, DomTree &dt, LoopInfo &li);

// The blocks after loop `loop`, which get no other predecessors than those in
// the loop. New blocks have no number.
void insertExits(Func &f, const DomTree &dt, const LoopInfo &li, uint32_t loop, Vec<BlockId> &exits);

// A phi that changes by the same step in each iteration, in bytes if it is an
// address.
struct Induction {
  OpId phi, next, start;
  int64_t step;
};
// False if `phi`, in a loop header with two predecessors, is none. The first
// value comes from predecessor `entry`. A step is a constant or one of `ones`,
// which are taken for 1.
bool findInduction(const Func &f, const ModuleInfo &m, OpId phi, uint32_t entry, Induction &i,
                   std::span<const OpId> ones = {});

// The loop goes on while the induction, or its next value, is `pred` to `bound`.
struct Counter : Induction {
  OpId bound;
  Pred pred;
  bool tests_next;
  // Added to the value that is compared, or None. The step is 1 or -1 then.
  OpId offset;
};
// Finds the induction that decides at the end of `latch` whether to go back to
// `header`. It cannot jump over an invariant bound; only if `pred` includes that,
// it may wrap around at it.
bool findCounter(const Func &f, const ModuleInfo &m, BlockId header, BlockId latch, Counter &c,
                 std::span<const OpId> ones = {});
} // namespace miniopt
