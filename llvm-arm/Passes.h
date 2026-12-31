//===- Passes.h - Passes of miniopt on LLVM IR -----------------*- C++ -*-===//
#pragma once

#include "Analysis.h"
#include "Passes/Passes.h"

namespace arm {
// The integer types that miniopt computes with.
inline bool isInt(const Type *t) { return t->isIntegerTy() && t->getIntegerBitWidth() <= 64; }
inline const ConstantInt *asInt(const Value *v) {
  auto *c = dyn_cast<ConstantInt>(v);
  return c && isInt(c->getType()) ? c : nullptr;
}
inline Constant *getInt(Type *t, uint64_t v) {
  return ConstantInt::get(t, t->getIntegerBitWidth() < 64 ? v & ((1ull << t->getIntegerBitWidth()) - 1) : v);
}
GEPNoWrapFlags mergeOffsetFlags(GEPNoWrapFlags a, GEPNoWrapFlags b);

// A function of the C library that `cb` calls, and that is not the program's own.
bool isLibraryCall(CallTable &calls, const CallBase &cb, miniopt::Intrinsic kind);
Value *simplify(const DataLayout &dl, CallTable &calls, Instruction *i);

class GVN {
  struct Entry {
    uint32_t hash;
    Instruction *leader;
    uintptr_t state;
    uint32_t older;
  };
  struct OlderAccess {
    Instruction *i;
    uint32_t next;
  };

  CallTable &calls;
  const DataLayout &dl;
  DomTree &dt;
  AliasAnalysis aa;
  MemorySSA mssa;
  OwnedVec<Entry> table;
  OwnedVec<OlderAccess> older_accesses;
  struct Source {
    Instruction *access = nullptr;
    uint32_t join = ~0u;
  };
  struct Join {
    uint32_t block;
    Value *pointer;
    uint32_t first_source;
    Value *value;
  };
  OwnedVec<Join> joins;
  OwnedVec<Source> sources;
  struct LoopLoad {
    LoadInst *load;
    uint32_t block;
  };
  OwnedVec<LoopLoad> loop_loads;
  DenseMap<Value *, Value *> merged;
  SmallVector<BasicBlock *, 8> predsOf(BasicBlock *bb) const;
  Source findSource(Value *pointer, Type *type, uintptr_t state, uint32_t block);
  bool findSources(LoadInst *load, bool is_walk_done);
  Value *valueOf(Source s, LoadInst *load);
  // Memory states may still name them.
  SmallVector<Instruction *> dead_stores;

  bool isEqual(const Entry &e, const Instruction *i, uintptr_t state) const;
  template <class Fn> Entry &probe(uint32_t hash, Fn matches);
  Entry &find(const Instruction *i, uintptr_t state, uint32_t hash);
  Instruction *findLeader(Instruction *i, uintptr_t state);
  bool is_null_valid = false;
  DenseMap<const Value *, uint32_t> accessed_in;
  bool isAccessed(const Value *v, uint32_t block) const;
  void recordAccess(const Value *pointer, uint32_t block);
  using Edge = std::pair<BasicBlock *, BasicBlock *>;
  struct Fact {
    miniopt::ValueRange range;
    uint32_t block, next;
  };
  OwnedVec<Fact> facts;
  DenseMap<const Value *, uint32_t> facts_of;
  int decide(const Value *x, const miniopt::ValueRange &is_true, const miniopt::ValueRange &is_false,
             uint32_t block) const;
  Value *decide(ICmpInst *cmp);
  bool replaceBelow(Edge e, Value *v, Value *by);
  bool propagateEquality(Edge e, Value *cond, bool is_true, unsigned depth = 4);
  bool visit(Instruction *i, uintptr_t &state);

public:
  decltype(miniopt::Statistics::gvn) stats;
  GVN(const DataLayout &dl, CallTable &calls, DomTree &dt) : calls(calls), dl(dl), dt(dt), aa(dl, calls) {}
  bool run(Function &f);
};

class LICM {
  CallTable &calls;
  DomTree &dt;
  LoopInfo li;
  AliasAnalysis aa;
  MemorySSA mssa;
  OwnedVec<BasicBlock *> preheaders;
  OwnedVec<uint8_t> stops, reached;
  OwnedVec<uint32_t> visited, visited_for;

  bool mayStop(const Instruction *i) const;
  bool blockMayStop(uint32_t block);
  bool isAlwaysReached(uint32_t block);
  bool isDefinedIn(uintptr_t state, uint32_t loop) const;
  bool hoist(Instruction *i, uint32_t block, uintptr_t state, bool stopped);

public:
  decltype(miniopt::Statistics::licm) stats;
  LICM(const DataLayout &dl, CallTable &calls, DomTree &dt) : calls(calls), dt(dt), aa(dl, calls) {}
  bool run(Function &f);
};

class InstCombine {
  using Fold = miniopt::InstCombine::Fold;
  CallTable &calls;
  const DataLayout &dl;
  DomTree &dt;

  bool isDead(Value *v);
  void erase(SmallVector<Instruction *, 8> dead);
  void eraseIfDead(Value *v);
  void replace(Instruction *i, Value *by);
  Instruction *become(Fold kind, Instruction *i, Instruction *new_inst);
  Instruction *setOperands(Fold kind, Instruction *i, Value *x, Value *y);
  Instruction *foldBinary(BinaryOperator *i);
  Instruction *foldCast(CastInst *i);
  Instruction *foldICmp(ICmpInst *i);
  Instruction *foldICmpConstant(ICmpInst *i, const ConstantInt *y);
  Instruction *foldRangeTests(Instruction *i, Value *a, Value *b, bool is_and);
  Instruction *foldSelect(SelectInst *i);
  Instruction *foldGEP(GetElementPtrInst *i);
  Instruction *splitOffset(GetElementPtrInst *i);
  Instruction *foldPhi(PHINode *i);
  Instruction *foldPow(CallInst *i);
  Instruction *foldCall(CallInst *i);
  Instruction *foldBranch(CondBrInst *i);
  Instruction *fold(Instruction *i);
  bool visit(Instruction *i);

public:
  uint64_t counts[miniopt::InstCombine::NumFolds] = {};
  InstCombine(const DataLayout &dl, CallTable &calls, DomTree &dt) : calls(calls), dl(dl), dt(dt) {}
  bool run(Function &f);
};
} // namespace arm
