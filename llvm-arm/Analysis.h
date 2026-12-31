//===- Analysis.h - Analyses of miniopt on LLVM IR -------------*- C++ -*-===//
// The same algorithms as in lib/Passes. Blocks have numbers, so tables of
// blocks are arrays; tables of instructions are hash tables.
#pragma once

#include "IR/IR.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/InstrTypes.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Operator.h"

namespace arm {
using namespace llvm;
using miniopt::OwnedVec;

struct DomTree {
  static constexpr uint32_t none = ~0u;
  const Function *of = nullptr;
  bool has_frontiers = false;
  OwnedVec<BasicBlock *> rpo;
  // Indexed by BasicBlock::getNumber().
  OwnedVec<uint32_t> numbers;
  OwnedVec<uint32_t> idom, enter, leave, preorder;
  // Edges between RPO numbers; walking the use list of a block costs more.
  OwnedVec<uint32_t> pred_begin, pred_pool, succ_begin, succ_pool;
  OwnedVec<uint32_t> frontier;
  struct Link {
    uint32_t block, next;
  };
  OwnedVec<Link> frontier_links;
  // Scratch arrays of compute(), members to keep their memory.
  OwnedVec<uint32_t> pre_of, order, up, dom, semi, least, path;

  void compute(Function &f);
  void require(Function &f) {
    if (of != &f)
      compute(f);
  }
  void requireFrontiers();
  template <class Fn> void visitFrontiers(OwnedVec<uint32_t> &worklist, Fn visit) const {
    while (!worklist.empty()) {
      uint32_t n = worklist.pop();
      for (uint32_t link = frontier[n]; link != none; link = frontier_links[link].next)
        if (visit(frontier_links[link].block))
          worklist.push(frontier_links[link].block);
    }
  }
  bool dominates(uint32_t a, uint32_t b) const { return enter[a] <= enter[b] && enter[b] < leave[a]; }
  uint32_t number(const BasicBlock *bb) const { return numbers[bb->getNumber()]; }
  uint32_t number(const Instruction *i) const { return number(i->getParent()); }
  std::span<const uint32_t> preds(uint32_t n) const {
    return pred_pool.slice(pred_begin[n], pred_begin[n + 1] - pred_begin[n]);
  }
  std::span<const uint32_t> succs(uint32_t n) const {
    return succ_pool.slice(succ_begin[n], succ_begin[n + 1] - succ_begin[n]);
  }
};

struct LoopInfo {
  static constexpr uint32_t none = ~0u;
  struct Loop {
    uint32_t header, parent;
  };
  OwnedVec<Loop> loops;
  OwnedVec<uint32_t> loop_of;

  void compute(const DomTree &dt);
  bool contains(uint32_t loop, uint32_t block) const {
    uint32_t k = loop_of[block];
    while (k < loop)
      k = loops[k].parent;
    return k == loop;
  }

private:
  OwnedVec<uint32_t> worklist;
};

BasicBlock *getPreheader(const DomTree &dt, const LoopInfo &li, uint32_t loop);
bool insertPreheaders(Function &f, const DomTree &dt, const LoopInfo &li);

// The effects of calls, by callee and attributes.
class CallTable {
  DenseMap<std::pair<void *, const Value *>, miniopt::CallInfo> infos[4];

public:
  CallTable(const Module &m, const DenseSet<const Function *> &functions);
  // Before any pass, as in miniopt.
  DenseSet<const Value *> uncaptured_variables;
  const miniopt::CallInfo &get(const CallBase &cb);
};

struct MemoryRef {
  const Value *anchor;
  int64_t offset;
  uint64_t size;
  const Value *object;
  const MDNode *tag;
  bool in_bounds = true;
};

class AliasAnalysis {
  const DataLayout &dl;
  CallTable &calls;
  // Whether an object is captured, if isUncaptured() was called for it.
  mutable DenseMap<const Value *, bool> captures;
  // The blocks at whose end an object of the caller may be gone; null: not
  // computed.
  mutable SmallPtrSet<const BasicBlock *, 16> after_free;
  mutable const Function *after_free_of = nullptr;
  const MDNode *errno_tag = nullptr;
  bool is_freestanding = false;

  bool isLocalObject(const Value *v) const;
  bool isIdentified(const Value *v) const;
  bool isBehind(const MemoryRef &a, const MemoryRef &b) const;
  bool mayPointTo(const Value *v, const Value *variable) const;
  bool mayBeErrno(const MemoryRef &ref) const;
  bool isCaptured(const Value *v) const;
  bool mayBeFreed(const BasicBlock *bb) const;
  bool isUncaptured(const Value *v) const;

public:
  AliasAnalysis(const DataLayout &dl, CallTable &calls) : dl(dl), calls(calls) {}
  void init(const Function &f);
  MemoryRef getRef(const Value *pointer, uint64_t size, const MDNode *tag) const;
  MemoryRef getRef(const Instruction *i) const;
  bool mayAliasTags(const MDNode *a, const MDNode *b) const;
  bool mayAlias(const MemoryRef &a, const MemoryRef &b) const;
  bool pointsToConstantMemory(const MemoryRef &a) const;
  bool isDereferenceable(const MemoryRef &a, Align alignment, const BasicBlock *bb) const;
  bool isClobber(const Instruction *i) const {
    if (isa<StoreInst, AtomicRMWInst, AtomicCmpXchgInst, FenceInst>(i))
      return true;
    if (auto *load = dyn_cast<LoadInst>(i))
      return load->isAtomic();
    auto *cb = dyn_cast<CallBase>(i);
    return cb && calls.get(*cb).writes;
  }
  bool mayWrite(const Instruction *i, const MemoryRef &ref) const;
};

// A state is a pointer to the instruction that made it, or 2 n + 1 for the phi
// of block n, or entry.
class MemorySSA {
  const DomTree *dt = nullptr;
  const AliasAnalysis *aa = nullptr;
  DenseMap<const Instruction *, uintptr_t> before;
  OwnedVec<uintptr_t> in, out;
  OwnedVec<uintptr_t> worklist, visited_phis;
  OwnedVec<uint32_t> blocks;
  // By block; clobber_ends: the end of the range of each.
  OwnedVec<const Instruction *> clobbers;
  OwnedVec<uint32_t> clobber_ends;

  bool isInvariantIn(const Value *v, uint32_t block) const;
  uintptr_t skipPhi(uintptr_t state, const MemoryRef &ref, unsigned &budget);

public:
  static constexpr uintptr_t entry = ~uintptr_t(0), unknown = entry - 2;
  static bool isPhi(uintptr_t state) { return state & 1; }
  static uint32_t phiBlock(uintptr_t state) { return state >> 1; }

  void compute(DomTree &dt, const AliasAnalysis &aa);
  uintptr_t stateAt(uint32_t block) const { return in[block]; }
  uintptr_t stateAfter(uint32_t block) const { return out[block]; }
  uintptr_t findClobber(uintptr_t state, const MemoryRef &ref);
};

bool isRemovable(CallTable &calls, const Instruction *i);
bool isSpeculatable(CallTable &calls, const Instruction *i);
bool removeDeadInsts(CallTable &calls, const OwnedVec<BasicBlock *> &rpo);
// Drops the facts that miniopt keeps in Attachment::meta.
void dropFacts(Instruction *i);
bool hasSameFacts(const Instruction *a, const Instruction *b);
bool hasFacts(const Instruction *i);
} // namespace arm
