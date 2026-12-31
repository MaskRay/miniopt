//===- DomTree.cpp --------------------------------------------------------===//
#include "IR/DomTree.h"
#include <algorithm>

namespace miniopt {
// Semi-NCA: Georgiadis, "Linear-Time Algorithms for Dominators and Related
// Problems". Until the end, blocks are numbers in the preorder of the walk.
void DomTree::compute(const Func &f) {
  of = &f;
  has_frontiers = has_loops = false;
  number.assign(f.numBlocks(), none);
  rpo.clear();
  order.clear();
  up.clear();
  auto visit = [&](BlockId b, BlockId parent) {
    if (number[b] != none)
      return false;
    number[b] = order.size();
    order.push(b);
    up.push(number[parent]);
    return true;
  };
  stack.clear();
  stack.extend(f.numBlocks());
  walkDepthFirst(f, stack.begin(), visit, [&](BlockId b) { rpo.push(b); });
  std::ranges::reverse(rpo);

  uint32_t size = order.size();
  dom.assign(size, 0);
  semi.assign(size, 0);
  least.assign(size, 0);
  for (uint32_t i = 0; i != size; ++i) {
    dom[i] = up[i];
    least[i] = i;
  }
  // The least semidominator of x and its ancestors after t. up skips the
  // ancestors that least covers.
  auto eval = [&](uint32_t x, uint32_t t) {
    for (; up[x] > t; x = up[x])
      path.push(x);
    uint32_t top = up[x], min = least[x];
    while (!path.empty()) {
      x = path.pop();
      min = least[x] = std::min(least[x], min);
      up[x] = top;
    }
    return min;
  };
  for (uint32_t i = size; --i;) {
    uint32_t min = i;
    for (BlockId p : f.preds(order[i]))
      if (number[p] != none)
        min = std::min(min, eval(number[p], i));
    semi[i] = least[i] = min;
  }
  // The nearest common ancestor of the parent and the semidominator.
  for (uint32_t i = 1; i < size; ++i)
    while (dom[i] > semi[i])
      dom[i] = dom[dom[i]];

  for (uint32_t i = 0; i != size; ++i)
    number[rpo[i]] = i;
  idom.assign(size, 0);
  for (uint32_t i = 1; i < size; ++i)
    idom[number[order[i]]] = number[order[dom[i]]];

  // Parents have smaller numbers: subtree sizes bottom up, then positions.
  enter.assign(rpo.size(), 1);
  leave.assign(rpo.size(), 0);
  for (uint32_t i = rpo.size(); --i;)
    enter[idom[i]] += enter[i];
  leave[0] = enter[0];
  enter[0] = 0;
  // leave[p] - next[p] nodes of the subtree of p have no position yet.
  OwnedVec<uint32_t> &next = up;
  next.assign(rpo.size(), 1);
  preorder.clear();
  preorder.extend(rpo.size());
  preorder[0] = 0;
  for (uint32_t i = 1; i != rpo.size(); ++i) {
    uint32_t p = idom[i], size = enter[i];
    enter[i] = next[p];
    next[p] += size;
    leave[i] = enter[i] + size;
    next[i] = enter[i] + 1;
    preorder[enter[i]] = i;
  }
}

void DomTree::require(Func &f) {
  if (of == &f)
    return;
  compute(f);
  removeUnreachable(f, rpo);
}

bool DomTree::isCurrent(const Func &f) const {
  DomTree new_tree;
  new_tree.compute(f);
  if (new_tree.rpo.size() != rpo.size() || number.size() != f.numBlocks())
    return false;
  for (uint32_t i = 0; i != rpo.size(); ++i) {
    uint32_t k = new_tree.number[rpo[i]];
    if (k == none || new_tree.rpo[new_tree.idom[k]] != rpo[idom[i]])
      return false;
  }
  return true;
}

void DomTree::requireFrontiers(const Func &f) {
  if (has_frontiers)
    return;
  has_frontiers = true;
  frontier.assign(rpo.size(), none);
  frontier_links.clear();
  for (uint32_t i = 0; i != rpo.size(); ++i) {
    if (f.numPreds(rpo[i]) < 2)
      continue;
    for (BlockId p : f.preds(rpo[i]))
      for (uint32_t a = number[p]; a != idom[i]; a = idom[a]) {
        if (frontier[a] != none && frontier_links[frontier[a]].block == i)
          break; // So have the dominators of a.
        frontier[a] = frontier_links.push({i, frontier[a]});
      }
  }
}
} // namespace miniopt
