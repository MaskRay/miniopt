//===- Passes.h - Function passes ------------------------------*- C++ -*-===//
#pragma once

#include "Passes/LoadSpeculation.h"
#include "Passes/Loops.h"
#include "Passes/Memory.h"
#include "Passes/SSARepair.h"
#include "Passes/Simplify.h"
#include <condition_variable>
#include <mutex>
#include <vector>

namespace miniopt {
struct PassContext;
struct Statistics;

// An object is made for one run: its arrays are in `temp`, which is reset
// afterwards.
class Pass {
protected:
  ModuleInfo &m;
  Temp &temp;
  DomTree &dt;
  LoopInfo &li;
  Statistics &stats;

  // The low bits of `v` as a constant of the integer type `t`.
  OpId getInt(Func &f, TypeId t, uint64_t v) const {
    return f.getConst(Opcode::ConstInt, t, v & lowBits(m.types[t].bits));
  }

public:
  explicit Pass(PassContext &c);
};

// Replaces stack slots by values.
class Mem2Reg {
  struct Var {
    OpId alloca;
    // Type of the first access, or of a store with smaller elements; other accesses are cast.
    TypeId type;
    bool promotable, has_type, has_pointer;
    // Heads of the lists of blocks with a store, and with a load before any
    // store.
    uint32_t defs, exposed_uses;
    // Last block that was added to each list.
    uint32_t last_def, last_use;
    // Range in debug_records.
    uint32_t first_record, end_record;
  };
  // A load or store of a slot.
  struct Access {
    OpId op;
    uint32_t var;
  };
  struct Link {
    uint32_t value, next;
  };
  struct NewPhi {
    OpId phi;
    uint32_t var, next;
  };
  struct Scope {
    uint32_t leave, mark;
  };
  struct Undo {
    uint32_t var;
    OpId old;
  };

  ModuleInfo &m;
  Temp &temp;
  Vec<Var> vars;
  // Index into vars of the slot that a load or store accesses.
  Vec<uint32_t, OpId> var_of;
  uint32_t num_marked = 0;
  // By block; access_ends: the end of the range of each.
  Vec<Access> accesses;
  Vec<uint32_t> access_ends;
  Vec<Link> links;
  // Heads of the lists of phis that this pass adds to a block.
  Vec<uint32_t> block_phis;
  Vec<NewPhi> new_phis;
  // Stamps by block: one more than the variable that set them last.
  Vec<uint32_t> live_in, is_def, has_phi;
  Vec<uint32_t> worklist;
  Vec<OpId> current;
  Vec<Undo> undo_log;
  Vec<Scope> scopes;
  // Those of the promoted slots.
  Vec<DebugRecord> debug_records;

  void access(uint32_t v, TypeId type, bool is_store, uint32_t n);
  bool markAccesses(const Func &f, uint32_t v);
  bool collect(Func &f, const DomTree &dt);
  void placePhis(Func &f, DomTree &dt, uint32_t v);
  void rename(Func &f, const DomTree &dt);

public:
  // Those that run could not promote.
  Vec<OpId> slots;

  Mem2Reg(ModuleInfo &m, Temp &temp) : m(m), temp(temp) {}
  // Whether one cast turns `from` into `to` and keeps all bits.
  bool canConvert(TypeId from, TypeId to) const;
  // Returns whether poison in a value of type `a` may be more precise than in `b`, a type of the same size.
  bool hasSmallerElements(TypeId a, TypeId b) const;
  // `f` has no unreachable blocks. Keeps the control flow.
  bool run(Func &f, DomTree &dt);
};

// Splits stack slots into the parts that are accessed separately, then
// promotes them.
class SROA : Pass {
  // The pointer alloca + offset; none is any other value.
  struct Pointer {
    uint32_t alloca = ~0u, offset = 0;
  };
  struct Alloca {
    OpId op;
    uint32_t size;
    // keep: some use is not understood. locked: an op of this round, of
    // another alloca, replaced one of the uses.
    bool keep = false, locked = false;
    // Head of a list in slices.
    uint32_t first_slice = ~0u;
  };
  // An access of bytes [begin, end).
  struct Slice {
    uint32_t alloca, begin, end;
    OpId op;
    uint32_t next = ~0u;
  };
  struct Partition {
    uint32_t begin, end;
    TypeId type;
    // has_elements: some access is one element of the vector type, or some
    // bytes of the integer.
    bool promotable, has_type, is_read, has_elements;
    OpId new_alloca;
    // Mask of the bits that some access writes, for the first 64 bits.
    uint64_t written = 0;
  };

  Mem2Reg mem2reg{m, temp};
  LoadSpeculation speculation{m, temp};
  Vec<Pointer, OpId> pointers;
  Vec<Alloca> allocas;
  Vec<Slice> slices;
  // Those of the slot that is split.
  Vec<Slice> slot_slices;
  // Loads and stores of structs.
  Vec<Slice> structs;
  // Whether some select has a pointer into a slot.
  bool has_selects = false;
  Vec<OpId> worklist;
  Vec<Partition> partitions;
  // Those of the slot that is split.
  Vec<DebugRecord> debug_records;

  Pointer pointer(OpId v) const { return uint32_t(v) < pointers.size() ? pointers[v] : Pointer(); }
  void keep(OpId v) {
    if (Pointer p = pointer(v); p.alloca != ~0u)
      allocas[p.alloca].keep = true;
  }
  void addSlice(Slice s, bool is_struct);
  void addSlice(OpId op, OpId ptr, uint64_t size, bool is_struct);
  void visit(Func &f, UseRef u);
  void collect(Func &f);
  bool speculateLoads(Func &f);
  bool splitStructs(Func &f);
  void makePartitions(Func &f, std::span<const Slice> s);
  bool canPromote(Func &f, Partition &p, std::span<const Slice> s);
  OpId offsetPointer(Func &f, OpId before, OpId ptr, uint64_t offset);
  void addRecords(Func &f, uint32_t begin, uint32_t end, OpId value, bool is_address, OpId after, BlockId b);
  void rewriteMemIntrinsic(Func &f, const Slice &s);
  void rewriteElement(Func &f, const Slice &s, const Partition &p);
  bool split(Func &f, uint32_t a, std::span<const Slice> s);
  bool replaceByConstant(Func &f, OpId slot);
  bool forwardMemset(Func &f, OpId slot, OpId memset);
  bool splitAll(Func &f, bool &again);

public:
  using Pass::Pass;
  bool run(Func &f);
};

// Folds branches, merges blocks and turns small branches into selects.
class SimplifyCFG : Pass {
  Vec<BlockId> rpo;
  // Whether an edge from a block that is not before it enters the block.
  Vec<bool, BlockId> is_header;
  Vec<OpId> worklist;

  void findHeaders(const Func &f, const Vec<BlockId> &order);
  void replaceByConstant(Func &f, OpId op, OpId c);
  void branchTo(Func &f, BlockId b, uint32_t i);
  bool simplifyPhis(Func &f, BlockId b);
  bool switchToBranch(Func &f, BlockId b);
  bool shiftCases(Func &f, BlockId b);
  bool foldTerminator(Func &f, BlockId b);
  bool mergeSuccessor(Func &f, BlockId b);
  bool skipEmptyBlock(Func &f, BlockId b);
  bool phisStayLocal(const Func &f, BlockId b) const;
  bool skipBranchOnPhi(Func &f, BlockId b);
  bool canSpeculate(Func &f, BlockId b, BlockId pred, BlockId succ, unsigned &budget, OpId &store);
  bool foldToSelect(Func &f, BlockId b);
  bool sinkStore(Func &f, BlockId b);

public:
  using Pass::Pass;
  bool run(Func &f);
};

// Replaces ops by equal ones that dominate them: Briggs, Cooper and Simpson,
// "Value Numbering", in one walk over the dominator tree. Loads are equal if
// the latest write that can reach them is the same.
class GVN : Pass {
  struct Entry {
    uint32_t hash;
    // A Store stands for a load of what it stores.
    OpId leader;
    // Loads, and calls that read memory: the state of the memory.
    uint32_t state;
    // The access that was the leader before, in older_accesses, or ~0.
    uint32_t older;
  };
  struct OlderAccess {
    OpId op;
    uint32_t next;
  };

  AliasAnalysis aa{m, temp};
  MemorySSA mssa{temp};
  // Open addressing; a free slot has no leader. One entry for a key is
  // enough: a leader that dominates the current op would have been found
  // before one in a finished subtree was added.
  Vec<Entry> table;
  Vec<OlderAccess> older_accesses;
  // What a load finds in memory: what `access` read or wrote, or what is there
  // at the start of joins[join]. Neither if that is not known.
  struct Source {
    OpId access = OpId::None;
    uint32_t join = ~0u;
  };
  struct Join {
    uint32_t block;
    OpId pointer;
    // One for each predecessor.
    uint32_t first_source;
    // The value there, once it is known.
    OpId value;
    // The predecessor of the block of the load from which the search came.
    uint32_t way = ~0u;
  };
  Vec<Join> joins;
  Vec<Source> sources;
  // A load that finds in memory what is there at the start of `block`. This
  // depends on the end of a loop, which the walk has not seen.
  struct LoopLoad {
    OpId op;
    uint32_t block;
  };
  Vec<LoopLoad> loop_loads;
  // What replaces a loop load, which stays until the end, as it may be a leader.
  Vec<OpId, OpId> merged;
  Source findSource(const Func &f, OpId pointer, TypeId type, uint32_t state, uint32_t block);
  OpId addressBefore(const Func &f, OpId load, uint32_t i) const;
  bool findSources(Func &f, OpId op, bool is_walk_done);
  OpId valueOf(Func &f, Source s, OpId op);
  void addLeader(const Func &f, Entry &e, OpId op, uint32_t state, uint32_t hash);

  bool isEqual(const Func &f, const Entry &e, OpId op, uint32_t state) const;
  uint32_t hash(const Func &f, OpId op, uint32_t state) const;
  template <class Fn> Entry &probe(uint32_t hash, Fn matches);
  Entry &find(const Func &f, OpId op, uint32_t state, uint32_t hash);
  OpId findLeader(Func &f, OpId op, uint32_t state);
  void replace(Func &f, OpId op, OpId by);
  struct Edge {
    BlockId from, to;
  };
  // The last block of the walk that accessed memory through the pointer.
  Vec<uint32_t, OpId> accessed_in;
  bool isAccessed(const Func &f, OpId v, uint32_t block) const;
  void recordAccess(Func &f, OpId pointer, uint32_t block);
  // A comparison with a constant that is true in and below a block.
  struct Fact {
    ValueRange range;
    uint32_t block;
    // The one before about the same value, or ~0.
    uint32_t next;
  };
  Vec<Fact> facts;
  // The last fact about a value, or ~0.
  Vec<uint32_t, OpId> facts_of;
  // False if no Select has the value as its condition.
  Vec<bool, OpId> is_condition;
  bool isKnown(const Func &f, OpId v) const;
  // A comparison with the constant `c`, and the values for which it is true and false.
  struct Comparison {
    Pred pred;
    uint64_t c;
    unsigned bits;
    ValueRange is_true, is_false;
    Comparison(Pred p, uint64_t c, unsigned bits)
        : pred(p), c(c), bits(bits), is_true(p, c, bits), is_false(invertPred(p), c, bits) {}
    // Whether, if the result for x is `result`, it is also that for all v with v p x.
    bool holdsBeyond(int result, Pred p) const {
      const ValueRange &r = result ? is_true : is_false;
      const bool is_less = p == Pred::ULT || p == Pred::ULE || p == Pred::SLT || p == Pred::SLE;
      const uint64_t least = isSigned(p) ? 1ull << (bits - 1) : 0;
      return (is_less ? r.begin : (r.begin + r.size) & r.mask) == least;
    }
  };
  int decide(OpId x, const ValueRange &is_true, const ValueRange &is_false, uint32_t block) const;
  int decide(const Func &f, const Comparison &cmp, OpId v, uint32_t block, unsigned depth = 3) const;
  int decideIf(const Func &f, const Comparison &cmp, OpId v, OpId cond, bool holds) const;
  OpId decide(Func &f, OpId op, uint32_t block);
  void addEntries(const Func &f);
  OpId conditionOf(Func &f, OpId op, uint32_t block);
  bool replaceBelow(Func &f, Edge e, OpId v, OpId by);
  bool propagateEquality(Func &f, Edge e, OpId cond, bool is_true, unsigned depth = 4);
  bool visit(Func &f, OpId op, uint32_t &state);

public:
  using Pass::Pass;
  bool run(Func &f);
};

// Replaces ops by cheaper or simpler ones, in one walk in reverse post-order.
// An op is folded again until nothing applies; its users come later.
class InstCombine : Pass {
public:
  enum Fold {
#define FOLD(Name) Name,
#include "Passes/Folds.def"
    NumFolds
  };
  using Pass::Pass;
  bool run(Func &f);

private:
  // Uses of a slot that isOnlyWrite() looks at.
  static constexpr uint32_t max_slot_uses = 64;
  LoadSpeculation speculation{m, temp};

  bool isInt(TypeId t) const { return m.types[t].kind == TypeKind::Int; }
  unsigned width(const Func &f, OpId v) const { return m.types[f[v].type].bits; }
  void eraseIfDead(Func &f, OpId v);
  void remove(Func &f, OpId op);
  bool replace(Func &f, OpId op, Fold kind, OpId by);
  bool change(Func &f, OpId op, Fold kind, Opcode opc, unsigned flags, std::initializer_list<OpId> operands,
              uint32_t extra = 0);
  OpId insertNot(Func &f, OpId before, OpId v);

  struct Assumed {
    OpId phi;
    const Assumed *next;
  };
  bool isNonNegative(const Func &f, OpId v, const Assumed *assumed = nullptr, unsigned depth = 0) const;
  bool canNarrow(const Func &f, OpId v, unsigned bits, unsigned depth) const;
  OpId narrow(Func &f, OpId before, OpId v, TypeId t);
  bool foldTrunc(Func &f, OpId op);
  bool foldBinary(Func &f, OpId op);
  bool foldCast(Func &f, OpId op);
  bool foldOpOfSelect(Func &f, OpId op);
  bool foldICmp(Func &f, OpId op);
  bool foldICmpConstant(Func &f, OpId op);
  bool foldRangeTests(Func &f, OpId op, OpId a, OpId b, bool is_and);
  bool foldSelect(Func &f, OpId op);
  bool foldToMinMax(Func &f, OpId op);
  bool foldMinMax(Func &f, OpId op);
  bool foldGEP(Func &f, OpId op);
  bool splitOffset(Func &f, OpId op);
  bool foldPhi(Func &f, OpId op);
  bool foldPow(Func &f, OpId op);
  bool foldStrcmp(Func &f, OpId op);
  bool foldCall(Func &f, OpId op);
  bool foldBranch(Func &f, OpId op);
  bool isOnlyWrite(const Func &f, OpId store) const;
  bool removeStoresOf(Func &f, OpId freeze);
  bool fold(Func &f, OpId op);
  bool visit(Func &f, OpId op);
};

// Copies the header of a loop that tests at the top to the preheader. The test
// is at the bottom then, and what follows the header runs whenever the
// preheader does.
class LoopRotate : Pass {
  struct Rotation {
    BlockId header, preheader;
    // End in copies.
    uint32_t copies_end;
  };
  // A value of the header and the one of the first iteration.
  struct Copy {
    OpId original, first;
  };

  Vec<Rotation> rotations;
  Vec<Copy> copies;
  Vec<OpId, OpId> first_of;
  SSARepair repair{dt, temp};

  bool canRotate(const Func &f, uint32_t loop) const;
  void rotate(Func &f, uint32_t loop);

public:
  using Pass::Pass;
  bool run(Func &f);
};

// Replaces strcmp and strncmp with a short constant string by comparisons of bytes, if only equality matters. Jump
// threading then branches on them directly.
class ExpandStrcmp : Pass {
  // With the null byte.
  static constexpr uint64_t max_bytes = 4;

  uint64_t numBytes(const Func &f, OpId call, OpId string) const;
  void expand(Func &f, OpId call, OpId x, OpId string, uint64_t num_bytes);

public:
  using Pass::Pass;
  bool run(Func &f);
};

// Lets the predecessors for which a branch is decided skip it. Those that lead
// to one successor share a copy of the block.
class JumpThreading : Pass {
  // LLVM's jump-threading-threshold.
  static constexpr uint32_t max_size = 6;
  struct Threaded {
    uint32_t first_block, num_blocks, first_value, num_live_outs;
  };

  // The blocks that end with a CondBr on a value.
  struct Branches {
    BlockId block = BlockId::None;
    bool has_several = false;
  };

  SSARepair repair{dt, temp};
  Vec<bool, BlockId> is_header;
  // At the start of the round. A search of the uses for each block would be quadratic.
  Vec<Branches, OpId> branches;
  // Index in threaded if a block has copies since the dominator tree was computed, or none.
  Vec<uint32_t, BlockId> threaded_index;
  // Whether all predecessors of a block skip it since then.
  Vec<bool, BlockId> is_dead;
  // By op: its number among the live-outs of its block, if that is threaded.
  Vec<uint32_t, OpId> live_out_index;
  // By predecessor of the current block: the successor, or none.
  Vec<uint32_t> ways;
  // By op of the current block: its value in the current copy.
  Vec<OpId, OpId> copies;
  Vec<OpId> operands, live_outs;
  Vec<Threaded> threaded;
  // For each threaded block: the copies, then the block.
  Vec<BlockId> copy_blocks;
  // For each threaded block: the live-outs in each copy, then the live-outs.
  Vec<OpId> values;

  OpId getCopy(const Func &f, BlockId b, OpId v) const { return f[v].block == b ? copies[v] : v; }
  bool mayBeKnown(const Func &f, BlockId b, OpId v) const;
  bool mayFold(const Func &f, BlockId b, OpId v, unsigned depth) const;
  OpId readCopy(const Func &f, OpId v, BlockId p) const;
  OpId lookUp(Func &f, BlockId b, OpId v, BlockId p) const;
  OpId evaluate(Func &f, BlockId b, OpId v, uint32_t i, unsigned depth);
  bool collect(const Func &f, BlockId b);
  void copyFor(Func &f, BlockId b, uint32_t way);
  bool thread(Func &f, BlockId b);
  void repairUses(Func &f);

public:
  using Pass::Pass;
  bool run(Func &f);
};

// Sets the branch probabilities that __builtin_expect gives, and removes the calls of llvm.expect.
class LowerExpect : Pass {
  void markPhi(Func &f, OpId phi, uint64_t expected, uint32_t p);
  void lower(Func &f, OpId op, OpId expected, uint32_t p);

public:
  using Pass::Pass;
  bool run(Func &f);
};

// Replaces a call of the function itself just before it returns by a branch to
// its start. A value that is added to the result of the call, or multiplied or
// the like, goes to an accumulator, which each return adds to its value.
class TailRecursion : Pass {
  struct Site {
    // first: what uses the result of the call, unless that is returned.
    OpId call, first;
  };

  AliasAnalysis aa{m, temp};
  Vec<Site> sites;
  Vec<Edge> edges;
  // Dead: none.
  Opcode accumulator = Opcode::Dead;

  bool canReuseFrame(const Func &f);
  bool findCall(const Func &f, BlockId b);

public:
  using Pass::Pass;
  bool run(Func &f);
};

// Merges a chain of branches on comparisons of a value with constants into a switch, which the code generator turns
// into a range check, a test of bits or a tree of comparisons. It runs late, as the other passes learn from
// comparisons.
class ComparisonsToSwitch : Pass {
  // Code for a switch with two cases is not better than two branches. The time is quadratic in the number of cases.
  static constexpr uint32_t min_cases = 3, max_cases = 64;
  struct Test {
    OpId x = OpId::None;
    // The ICmp or the Switch.
    OpId op = OpId::None;
    // The successor if `x` is not one of the constants.
    uint32_t other = 0;
  };
  struct Case {
    OpId constant;
    Edge edge;
  };

  Vec<BlockId> chain;
  Vec<Case> cases;

  Test findTest(const Func &f, BlockId b) const;
  bool hasOtherValues(const Func &f, Edge edge) const;
  bool addCases(const Func &f, BlockId b, Test test);
  bool visit(Func &f, BlockId b);

public:
  using Pass::Pass;
  bool run(Func &f);
};

// Replaces a switch that only selects constants by arithmetic or a load:
// switch (x) { case 7: return 0; case 11: return 1; ... } => x - 7 < size ? table[x - 7] : default
// Also replaces a chain of branches on x == constant, which may end with selects.
class SwitchToLookup : Pass {
  static constexpr uint32_t min_cases = 3, max_size = 4096, none = ~0u;
  // `way`: the entry of the phis of `dest`.
  struct Case {
    uint64_t constant;
    uint32_t way;
  };
  enum Form { Same, Linear, Bits, Array, Addresses };
  // How the value of a phi depends on the index.
  struct Lookup {
    OpId phi;
    Form form;
    // Same: the value.
    OpId value;
    // Linear: base + index * factor. Bits: base + bits [index * width, (index + 1) * width) of `factor`.
    uint64_t base, factor;
    unsigned width;
    // Array: the variable, and whether its elements of `width` bits are signed. Addresses: the table.
    uint32_t symbol;
    bool is_signed;
    // Addresses: some entry is null.
    bool has_null;
  };

  OpId x;
  // The block with the switch, or those with the branches.
  Vec<BlockId> chain;
  Vec<Case> cases;
  // The edge that the values of `x` without a case take.
  Edge other;
  // The block to which all cases lead.
  BlockId dest;
  // The entry of `dest` for `other`, or none if the values of `x` between the cases cannot use the lookup.
  uint32_t default_way;
  // By case: how much its constant is greater than the base, and the index.
  Vec<uint64_t> offsets, indices;
  // By index. The value is not known if no case has the index and there is no default.
  Vec<uint64_t> values;
  Vec<bool> is_known;
  Vec<Lookup> lookups;

  uint32_t findWay(const Func &f, Edge e) const;
  bool addCase(const Func &f, OpId constant, Edge e);
  bool findCases(const Func &f, BlockId b);
  uint32_t findDefault(const Func &f);
  OpId valueOf(const Func &f, OpId phi, const Case *c) const;
  bool findLookup(const Func &f, OpId phi, uint32_t size);
  bool findAddresses(const Func &f, OpId phi, uint32_t size);
  bool findLookups(const Func &f, uint64_t last, unsigned shift, bool is_unreachable);
  OpId emit(Func &f, OpId before, const Lookup &x, OpId index);
  bool replace(Func &f);
  bool visit(Func &f, BlockId b);

public:
  using Pass::Pass;
  bool run(Func &f);
};

// Marks the calls that do not access the frame of the function: the code
// generator may turn those before a return into jumps.
class TailCalls : Pass {
  enum State : uint8_t {
    // An address in the frame.
    Address = 1 << 0,
    // A call that gets one.
    UsesFrame = 1 << 1,
    // Afterwards, calls that do not get one may know one.
    Escape = 1 << 2,
  };

  Vec<uint8_t, OpId> states;
  Vec<OpId> worklist;
  Vec<bool, BlockId> is_escaped;
  Vec<BlockId> blocks;

  void addAddress(OpId op);
  void findUses(const Func &f);

public:
  using Pass::Pass;
  bool run(Func &f);
};

// Cooper and Lu, "Register Promotion in C Programs": keeps what a loop stores
// to one address in a value, and stores it after the loop. If something else in
// the loop may read the memory, the stores stay and only the loads go.
class RegisterPromotion : Pass {
  struct Access {
    OpId op;
    uint32_t block;
  };

  AliasAnalysis aa{m, temp};
  Mem2Reg mem2reg{m, temp};
  // The accesses of the loop in question. None: promoted.
  Vec<Access> accesses;
  Vec<uint32_t> members;
  Vec<BlockId> exits;
  Vec<bool> has_store, is_done;
  // The alignment of the accesses that promote() creates.
  unsigned align = 0;
  // Set by moveVariables(): records of the variables in the memory that a loop keeps in a slot, as they are after the
  // loop.
  Vec<DebugRecord> debug_records;
  // By debug record. Records that the pass adds have no entry, as they are in no loop that is still to visit.
  Vec<BlockId> record_blocks;

  enum class Kind : uint8_t { None, Loads, All };
  bool isAlwaysRun(const Func &f, uint32_t loop, uint32_t n) const;
  Kind canPromote(const Func &f, uint32_t loop, uint32_t at, bool may_stop);
  void promote(Func &f, uint32_t loop, OpId store, Kind kind);
  void moveVariables(Func &f, uint32_t loop, OpId store, OpId slot);
  bool visit(Func &f, uint32_t loop);

public:
  using Pass::Pass;
  bool run(Func &f);
};

// What the callers of a finished function need to know about it.
struct InlineSummary {
  // What a call saves if it passes a constant, or the address of a slot.
  struct Saving {
    // At most, as it depends on the constant.
    int if_constant;
    int if_slot;
    // Whether the constant may fold an op, also one without a cost, such as a cast.
    bool has_folds;
  };
  struct Site {
    OpId call;
    float frequency;
    // The calls that were inlined to get a copied call.
    uint32_t history;
  };
  // It has something that cannot be copied.
  bool is_fixed = false;
  int cost = 0;
  // Raises the threshold for a callee that is one block, or has vectors.
  uint32_t bonus_percent = 0;
  uint32_t num_returns = 0;
  // The bytes of its slots.
  uint64_t stack_size = 0;
  // In reverse post-order.
  OwnedVec<BlockId> blocks;
  // The calls that may be inlined, also those of a parameter.
  OwnedVec<Site> sites;
  // One for each parameter.
  OwnedVec<Saving> savings;
};

// The direct calls between the functions of a module, before any pass.
class CallGraph {
  ModuleInfo &m;
  std::span<const Func> funcs;
  // What one function refers to, some of it several times.
  struct References {
    OwnedVec<uint32_t> functions;
    // Symbols, of the uncaptured variables only.
    OwnedVec<uint32_t> read, written;
  };
  std::vector<References> references;

public:
  static constexpr uint32_t none = ~0u;
  struct Call {
    uint32_t caller, callee;
  };
  // A post-order, and of each function its position there.
  OwnedVec<uint32_t> order, position;
  // Whether a function is on a cycle of calls.
  OwnedVec<bool> is_recursive;
  // Those of an earlier function, which must be finished before the caller. Also functions that are passed to a call.
  OwnedVec<Call> calls;
  std::vector<InlineSummary> summaries;
  // The infos of the calls of a function, unless its body may not be what runs,
  // or a function before it in a cycle calls it.
  std::vector<OwnedVec<uint32_t>> call_infos;

  CallGraph(ModuleInfo &m, std::span<const Func> funcs);
  uint32_t indexOf(const Func &f) const { return &f - funcs.data(); }
  const Func &operator[](uint32_t function) const { return funcs[function]; }
  // To be called for each function after its last pass; the calls may run at the
  // same time.
  void recordReferences(const Func &f);
  // Sets the elements of the functions that nothing refers to.
  void findDead(OwnedVec<bool> &is_dead) const;
  // Sets SymbolInfo::is_dead and erases the stores to the dead variables. `funcs`: those of the constructor.
  void removeUnreadStores(std::span<Func> funcs, const Vec<bool> &is_dead) const;
};

// Hands out functions to threads: those whose callees are finished, and first
// those with the longest chain of callers above them.
class Scheduler {
  std::mutex mutex;
  std::condition_variable changed;
  // The callers of function i are callers[first_caller[i]..first_caller[i + 1]).
  OwnedVec<uint32_t> first_caller, callers;
  // Calls of functions that are not finished.
  OwnedVec<uint32_t> num_pending;
  // Ops of the function and its longest chain of callers.
  OwnedVec<uint64_t> urgency;
  // A heap.
  OwnedVec<uint32_t> ready;
  uint32_t num_waiting;

  bool isLess(uint32_t a, uint32_t b) const { return urgency[a] != urgency[b] ? urgency[a] < urgency[b] : a > b; }

public:
  static constexpr uint32_t none = ~0u;
  Scheduler(const CallGraph &graph, std::span<const Func> funcs);
  // `finished`: the last function of this thread, or none. Waits until there is
  // a function to run; returns none if all have been handed out.
  uint32_t next(uint32_t finished);
};

// Replaces calls by the body of the callee. The caller of this pass visits the
// functions in order: a function comes after those that it calls, except in a
// cycle of calls, whose bodies are final by then.
class Inliner : Pass {
  // LLVM's numbers.
  static constexpr int inst_cost = 5, call_penalty = 25, last_call_bonus = 15000, indirect_call_bonus = 100;
  static constexpr int threshold = 225, size_threshold = 50, hint_threshold = 325, cold_threshold = 45;
  static constexpr uint64_t max_recursive_stack = 1024;
  // Runs of a block per call of its function.
  static constexpr float cold_frequency = 0.02, loop_iterations = 32;
  static constexpr uint32_t none = CallGraph::none;

  using Site = InlineSummary::Site;
  struct HistoryEntry {
    uint32_t function, next;
  };
  struct Return {
    BlockId from;
    OpId value;
  };

  Arena &arena;
  CallGraph &graph;
  OwnedVec<CallGraph::Call> &inlined;

  // The calls in the current caller, and what their histories refer to.
  Vec<Site> sites;
  Vec<HistoryEntry> histories;
  // For the function to summarize or collect, by number of the block.
  Vec<bool> is_dead_end;
  Vec<float> frequency;
  struct LoopEdges {
    float entry;
    uint32_t num_exits;
  };
  Vec<LoopEdges> loop_edges;
  // The cost of the blocks before n in the preorder of the dominator tree.
  Vec<int> costs_before;
  Vec<uint32_t, OpId> marks;
  uint32_t mark;
  Vec<OpId> worklist;
  // evaluate() creates the constants here, and the ops with only constant
  // operands.
  Func scratch;
  // The constant in scratch for each op of the callee, or None.
  Vec<OpId, OpId> known;
  Vec<bool, BlockId> is_reached, is_visited;
  // The only successor that a block goes to, or None.
  Vec<BlockId, BlockId> taken;
  // The state of the current call starts here.
  // Whether evaluate() got to the end, so that only what runs is copied.
  bool is_evaluated;
  Vec<uint32_t> live_preds;
  Vec<OpId, OpId> copies;
  Vec<BlockId, BlockId> copy_of, last_of;
  Vec<OpId> operands;
  Vec<BlockId> blocks;
  Vec<Edge> edges;
  Vec<Return> returns, resumes;
  uint32_t call_loc;
  struct LocCopy {
    uint32_t loc, copy;
  };
  LocCopy last_loc;
  // The copies of Func::inlined_calls, after that of the callee itself.
  Vec<uint32_t> call_copies;
  Vec<uint32_t> instance_copies;

  void estimateFrequencies(Func &f);
  int costOf(const Func &f, OpId op) const;
  int costBelow(const Func &f, BlockId b) const;
  InlineSummary::Saving savingOf(const Func &f, OpId arg);
  bool evaluate(const Func &f, OpId call, const Func &g, const InlineSummary &s, int cost, int limit,
                bool decides_branches = true);
  bool isWorthwhile(const Func &f, const Site &site, uint32_t callee, const InlineSummary &s);

  void findLivePreds(const Func &g, BlockId b);
  uint32_t copyLoc(Func &f, const Func &g, uint32_t loc);
  uint32_t copyInstance(Func &f, const Func &g, uint32_t instance);
  OpId getCopy(Func &f, const Func &g, OpId v);
  OpId copyOp(Func &f, const Func &g, OpId op, Opcode opc);
  OpId copyByVal(Func &f, OpId call, OpId v, uint32_t size, unsigned align);
  BlockId landingPadBody(Func &f, BlockId pad);
  void addResumes(Func &f, BlockId pad, uint32_t edge);
  void inlineCall(Func &f, const Site &site, uint32_t callee, const InlineSummary &s);

public:
  explicit Inliner(PassContext &c);
  bool run(Func &f);
  // Called once `f` is finished and before a caller is run.
  void summarize(Func &f);
};

// Finds what a finished function does that its callers can see, and lets the infos
// of its calls say so.
class CallEffects : Pass {
  const CallGraph &graph;
  AliasAnalysis aa{m, temp};
  CallInfo effects;

  void addAccess(const Func &f, OpId pointer, bool is_write);
  void addVolatile();
  void addCall(const Func &f, OpId op, bool is_recursive);

public:
  explicit CallEffects(PassContext &c);
  void run(Func &f);
};

// To be called before `op`, a store, memset or memcpy, is erased or sunk. Adds a debug record behind `op` for each
// variable in the memory that it writes, with the stored value if that is known, otherwise with None.
void recordLostStore(Func &f, const ModuleInfo &m, OpId op);

// Adds a debug record where a variable is in memory again after recordLostStore(), and one without a value where it may
// have changed.
class MemoryRecords : Pass {
  // Bytes of a variable that are in memory as a whole or not at all, at `offset` in the slot record.value. `size` is 0
  // if it is not known.
  struct Part {
    DebugRecord record;
    uint64_t offset, size;
    uint32_t next_of_instance;
  };
  AliasAnalysis aa{m, temp};
  Vec<Part> parts;
  Vec<uint32_t> parts_of_instance;
  // Bit set of the parts that may not be in memory at the op that visit() has reached.
  Vec<uint64_t> lost;

  void findParts(Func &f);
  void visit(Func &f, BlockId b, bool adds);

public:
  using Pass::Pass;
  bool run(Func &f);
};

// Removes loops without effect.
class LoopDeletion : Pass {
  // The blocks of the current loop, the header first, and the only one after it.
  Vec<BlockId> body;
  BlockId exit;
  // An edge from the loop to `exit`.
  uint32_t way_out;

  bool isFinite(const Func &f, uint32_t loop, BlockId latch) const;
  bool isDead(const Func &f, uint32_t loop);

public:
  using Pass::Pass;
  bool run(Func &f);
};

// Full unrolling: replaces a loop by copies of its iterations if their number
// is known and what is left of them is small.
class LoopUnroll : Pass {
  // Limits of the ops that stay (LLVM's), as copyOp() counts them, and of all that
  // are copied.
  static constexpr uint32_t max_size = 150, max_copied = 300;
  // The limit of stores, stored addresses and calls. Copies of them gain nothing but the test of the loop.
  static constexpr uint32_t max_fixed = 40;
  struct LiveOut {
    OpId value;
    uint32_t block;
  };
  struct Exit {
    Edge from;
    BlockId to;
    // A predecessor of to with the same phi operands but for the copies, which
    // start at values.
    uint32_t like, values;
  };
  struct Unrolled {
    uint32_t repairs_end, num_iterations, first_def;
  };

  SSARepair repair{dt, temp};
  // The current loop. Blocks are numbers of the dominator tree.
  Vec<uint32_t> body, inner_headers;
  Vec<LiveOut> live_outs;
  Vec<Exit> exits;
  Vec<OpId> exit_values;
  // size_limit: of the ops that stay.
  uint32_t size, num_copied, num_fixed, size_limit;
  // In the current iteration, by block and value.
  Vec<BlockId> copy_of;
  // The only successor that the copy of a block has, or ~0 if it has all.
  Vec<uint32_t> taken;
  Vec<OpId, OpId> copies;
  Vec<OpId> operands;
  Vec<BlockId> succs;
  // The loops unrolled since the dominator tree was computed, and the values to
  // repair after them.
  Vec<Unrolled> unrolled;
  Vec<LiveOut> repairs;
  // For each iteration, those of all live-outs.
  Vec<BlockId> def_blocks;
  Vec<OpId> def_values;
  // Whether def_values has the value.
  Vec<bool, OpId> is_recorded;
  // Of the ops of the current loop: whether each iteration computes the same.
  Vec<bool, OpId> is_invariant;

  OpId getCopy(OpId v) const { return uint32_t(v) < copies.size() && copies[v] != OpId::None ? copies[v] : v; }
  bool mayFold(const Func &f, OpId v, uint32_t loop, unsigned &budget) const;
  bool collect(const Func &f, uint32_t loop);
  Edge copyOfPred(const Func &f, BlockId b, uint32_t i) const;
  void copyPhis(Func &f, uint32_t n);
  void finishPhis(Func &f, uint32_t n);
  void mergeOffsets(Func &f, Op &def);
  void copyOp(Func &f, OpId op, BlockId to);
  bool copyTerminator(Func &f, uint32_t loop, uint32_t n, BlockId &next_header);
  bool copyIteration(Func &f, uint32_t loop, BlockId &header);
  bool unroll(Func &f, uint32_t loop);
  void repairUses(Func &f);

public:
  using Pass::Pass;
  bool run(Func &f);
};

// Loop-invariant code motion: moves each op to the preheader of the outermost
// loop in which it does not change and may run, in one walk over the blocks.
class LICM : Pass {
  AliasAnalysis aa{m, temp};
  MemorySSA mssa{temp};
  // Indexed by loop.
  Vec<BlockId> preheaders;
  // Per block: 0 unknown, 1 no, 2 yes.
  Vec<uint8_t> stops, reached;
  Vec<uint32_t> visited;
  // The last block for which the search saw this one.
  Vec<uint32_t> visited_for;

  bool blockMayStop(const Func &f, uint32_t block);
  bool isAlwaysReached(const Func &f, uint32_t block);
  bool hoist(Func &f, OpId op, uint32_t block, uint32_t state, bool stopped);

public:
  using Pass::Pass;
  bool run(Func &f);
};

// Induction variable widening: a counter that is extended in its loop, mostly as
// a subscript, becomes one of 64 bits.
class IndVarWiden : Pass {
  // The counter or an op computed from it.
  struct Narrow {
    OpId op;
    // Or used by one that is extended.
    bool is_extended;
  };

  BlockId preheader;
  TypeId wide_type;
  // How the current variable is extended, and the flag that its ops need for it.
  Opcode ext;
  uint8_t no_wrap;
  Vec<Narrow> narrow;
  // In narrow, or ~0.
  Vec<uint32_t, OpId> index_of;
  Vec<OpId, OpId> wide_of;
  // The values from outside of the loop in wide_of.
  Vec<OpId> extended;

  bool isExtension(const Op &def) const;
  OpId extend(Func &f, OpId v);
  bool widen(Func &f, uint32_t loop, OpId phi);
  void replace(Func &f, uint32_t latch);

public:
  using Pass::Pass;
  bool run(Func &f);
};

// Loop vectorization: runs several iterations of a loop at once if the loop is
// one block, whose accesses have a constant stride. The old loop does the rest,
// or all if the memory overlaps or there are few iterations. For x86-64 with
// SSE2. Of a loop that only counts, just the last iteration is left. Other loops
// keep what an iteration loads or stores in a register if the next one loads it
// again. It runs once in each function, after inlining.
class LoopVectorize : Pass {
  // Pairs of memory ranges compared before the loop, and limits on the loop.
  static constexpr uint32_t max_checks = 64, max_accesses = 64, max_size = 400;
  // Ops of a reduction.
  static constexpr uint32_t max_chain = 32;
  // Cost of a vector loop that still gets two vectors for each value.
  static constexpr uint32_t max_interleaved = 20;
  enum Need : uint8_t { Vector = 1, Scalar = 2 };
  struct Reduction {
    OpId phi, next, start;
    // Joins the results of the lanes, a and b: a select takes a if a keeps b.
    // Dead if the lanes run one after the other.
    Opcode join;
    // SGT and SLT also stand for OGT and OLT.
    Pred keeps;
    // If the result is 0, the scalar loop has to find its sign.
    bool has_unknown_zero = false;
    // Like min and max, but next may be known after a condition that is poison.
    bool is_last = false;
    // Those ops, in chain, if join is Dead.
    uint32_t first_op = 0, num_ops = 0;
  };
  struct Term {
    OpId value;
    uint64_t factor;
  };
  // The address is offset + the sum of the terms + step * iteration.
  struct Access {
    OpId op, object;
    uint32_t terms, num_terms;
    uint64_t offset;
    int64_t step;
    uint32_t size;
    // The first access that has the same terms and step.
    uint32_t group;
    // Some term is a Wrap.
    bool may_wrap;
  };
  // `value`, a ZExt in the loop, grows by `step` in each iteration if its operand does not wrap.
  struct Wrap {
    OpId value;
    int64_t step;
  };
  // Two groups that may overlap, a < b.
  struct Check {
    uint32_t a, b;
  };
  struct Range {
    OpId begin, end;
  };
  struct Splat {
    OpId value, vector;
  };

  AliasAnalysis aa{m, temp};
  TypeId int64_type;
  // The location for new ops.
  uint32_t loc;
  // The current loop is block b, entered by predecessor entry.
  BlockId b;
  uint32_t entry;
  Vec<OpId> body;
  // In body.
  Vec<uint32_t, OpId> index_of;
  Vec<Induction> inductions;
  // What inductions add in each iteration if it is no constant. The vector loop
  // runs only if all are 1.
  Vec<OpId> steps;
  Vec<Reduction> reductions;
  // The ops of all reductions but those by select.
  Vec<OpId> chain;
  Counter counter;
  // Those in the loop stand for their value in the first iteration.
  Vec<Term> terms;
  // The vector loop runs only if none of them wraps.
  Vec<Wrap> wraps;
  // The first ConstSymbol of each symbol.
  Vec<OpId> symbols;
  Vec<Access> accesses;
  Vec<Check> checks;
  // By group.
  Vec<Range> ranges;
  uint32_t max_lanes;
  // By index in body.
  Vec<uint8_t> needs;
  Vec<bool> is_reduced;
  Vec<OpId> live_outs;
  // The vector loop. It runs width * parts iterations at once.
  uint32_t width, parts;
  // Fewer iterations run in the scalar loop only.
  uint32_t min_count;
  BlockId vector_preheader, vector_body, middle;
  Vec<OpId> vectors, scalars;
  Vec<Splat> splats;
  Vec<uint32_t> mask;

  bool isInLoop(const Func &f, OpId v) const { return f[v].block == b; }
  const Induction *inductionOf(OpId phi) const;
  const Induction *truncatedInduction(const Func &f, OpId op) const;
  void assumeUnitStep(const Func &f, OpId phi, OpId next);
  bool findPhis(const Func &f);
  bool feedsOnlyPhi(const Func &f, const Reduction &r) const;
  bool findMinMax(const Func &f, Reduction &r) const;
  bool findLast(const Func &f, Reduction &r) const;
  bool findChain(const Func &f, Reduction &r);
  bool findOrdered(const Func &f, Reduction &r);
  bool findStep(const Func &f, OpId v, uint64_t &step, unsigned depth) const;
  bool addToAddress(const Func &f, OpId v, uint64_t factor, Access &a, unsigned depth);
  bool addAccess(const Func &f, OpId op);
  bool checkDependences(const Func &f);
  bool canWiden(const Func &f, OpId op) const;
  bool markNeeds(const Func &f);
  bool collect(const Func &f);
  bool findAccesses(const Func &f);
  bool onlyCounts(const Func &f) const;
  bool analyze(const Func &f);
  uint32_t cost(const Func &f, OpId op, uint32_t lanes) const;
  bool chooseWidth(const Func &f, uint64_t count);

  OpId append(Func &f, BlockId to, Opcode opc, TypeId type, unsigned flags, std::span<const OpId> operands,
              uint32_t extra = 0);
  OpId emit(Func &f, BlockId to, Opcode opc, TypeId type, unsigned flags, std::initializer_list<OpId> operands,
            uint32_t extra = 0);
  using Pass::getInt;
  OpId getInt(Func &f, uint64_t x) const { return getInt(f, int64_type, x); }
  OpId emit(Func &f, BlockId to, Opcode opc, OpId x, OpId y);
  OpId emit(Func &f, BlockId to, Pred p, OpId x, OpId y);
  OpId emitGEP(Func &f, BlockId to, OpId ptr, OpId v, uint64_t by = 1);
  OpId emitDiv(Func &f, BlockId to, OpId v, uint64_t by);
  OpId emitLast(Func &f, BlockId to);
  OpId emitCount(Func &f, BlockId to);
  OpId emitFirst(Func &f, BlockId to, OpId v);
  OpId emitBase(Func &f, BlockId to, const Access &a);
  bool findDistances(const Func &f, Check c, int64_t &low, int64_t &high) const;
  OpId emitChecks(Func &f, BlockId to, OpId count);
  OpId emitSteps(Func &f, BlockId to, OpId start, int64_t step, OpId count);
  OpId getSplat(Func &f, OpId v);
  OpId getVector(Func &f, OpId v, uint32_t part);
  OpId getScalar(const Func &f, OpId v) const;
  void widenInduction(Func &f, OpId op, const Induction &x);
  void widenAccess(Func &f, OpId op, uint32_t i);
  void widen(Func &f, uint32_t i);
  void startReduction(Func &f, const Reduction &r, OpId index);
  OpId reduce(Func &f, const Reduction &r);
  OpId reduceInOrder(Func &f, const Reduction &r);
  bool reuseAccesses(Func &f);
  void vectorize(Func &f, BlockId p, OpId count, uint64_t known_count);
  BlockId openPreheader(Func &f);
  void removeLoop(Func &f);
  bool mergeBlocks(Func &f, bool &changed);
  bool visit(Func &f);

public:
  using Pass::Pass;
  bool run(Func &f);
};

// How often the passes did something.
struct Statistics {
  uint64_t folds[InstCombine::NumFolds] = {};
  struct {
    uint64_t simplified = 0, equal = 0, loads = 0, merged_loads = 0, stores = 0;
  } gvn;
  struct {
    uint64_t hoisted = 0, loads = 0;
  } licm;
  struct {
    uint64_t rotated = 0, copied = 0, hoisted = 0;
  } loop_rotate;
  struct {
    uint64_t unrolled = 0, iterations = 0, copied = 0;
  } loop_unroll;
  uint64_t threaded = 0, threading_copied = 0;
  uint64_t inlined = 0, inline_copied = 0;
  uint64_t deleted_loops = 0;
  uint64_t tail_recursions = 0, tail_calls = 0, promoted = 0, widened = 0, extensions = 0, vectorized = 0, lookups = 0;
};

// What a thread keeps for all its passes.
struct alignas(64) PassContext {
  ModuleInfo &m;
  Arena &arena;
  // Null if functions are not inlined.
  CallGraph *graph;
  DomTree dt;
  LoopInfo li;
  Statistics stats;
  // The calls that were inlined.
  OwnedVec<CallGraph::Call> inlined;
};

inline Pass::Pass(PassContext &c) : m(c.m), temp(c.arena.temp), dt(c.dt), li(c.li), stats(c.stats) {}
inline Inliner::Inliner(PassContext &c) : Pass(c), arena(c.arena), graph(*c.graph), inlined(c.inlined) {}
} // namespace miniopt
