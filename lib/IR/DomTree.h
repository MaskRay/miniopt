//===- DomTree.h - Dominator tree ------------------------------*- C++ -*-===//
#pragma once

#include "IR/IR.h"

namespace miniopt {
// Blocks are numbered in reverse post-order. Everything but `number` is
// indexed by these numbers.
struct DomTree {
  // The function that this describes. A pass that adds or removes edges
  // clears it.
  const Func *of = nullptr;
  // Cleared by compute().
  bool has_frontiers = false, has_loops = false;
  OwnedVec<BlockId> rpo;
  // None for unreachable blocks.
  OwnedVec<uint32_t, BlockId> number;
  // The entry is its own parent.
  OwnedVec<uint32_t> idom;
  // Interval of the preorder of the tree that the subtree covers.
  OwnedVec<uint32_t> enter, leave;
  // The blocks in this preorder.
  OwnedVec<uint32_t> preorder;
  // Heads of the dominance frontiers in frontier_links.
  OwnedVec<uint32_t> frontier;
  struct Link {
    uint32_t block, next;
  };
  OwnedVec<Link> frontier_links;

  static constexpr uint32_t none = ~0u;

  void compute(const Func &f);
  // Computes the tree if it is out of date, and empties unreachable blocks.
  void require(Func &f);
  void requireFrontiers(const Func &f);
  // Whether each block still has the same immediate dominator.
  bool isCurrent(const Func &f) const;
  // Calls `visit` for the blocks in the frontiers of `worklist`, which it
  // empties. It returns whether the frontier of the block counts as well.
  template <class Fn> void visitFrontiers(Temp &temp, Vec<uint32_t> &worklist, Fn visit) const {
    while (!worklist.empty())
      for (uint32_t link = frontier[worklist.pop()]; link != none; link = frontier_links[link].next)
        if (visit(frontier_links[link].block))
          worklist.push(temp, frontier_links[link].block);
  }
  bool dominates(uint32_t a, uint32_t b) const { return enter[a] <= enter[b] && enter[b] < leave[a]; }

private:
  // Scratch arrays of compute(), members to keep their memory.
  OwnedVec<WalkFrame> stack;
  OwnedVec<BlockId> order;
  OwnedVec<uint32_t> up, dom, semi, least, path;
};
} // namespace miniopt
