//===- Memory.h - Alias queries and memory SSA -----------------*- C++ -*-===//
#pragma once

#include "IR/DomTree.h"

namespace miniopt {
// Bytes [offset, offset + size) from anchor.
struct MemoryRef {
  // The pointer without its constant offsets.
  OpId anchor;
  int64_t offset;
  // 0: unknown.
  uint64_t size;
  // The pointer without any offsets, as far as the search went.
  OpId object;
  uint32_t tag;
  // All of offset was added within one object.
  bool in_bounds = true;
};

class AliasAnalysis {
  const ModuleInfo &m;
  Temp &temp;
  const Func *f = nullptr;
  // Whether the function gives away the address of an alloca or a new object;
  // filled by isUncaptured().
  enum class Capture : uint8_t { Unknown, No, Yes };
  mutable Vec<Capture, OpId> captures;
  mutable Vec<OpId> worklist;
  // Whether an object of the caller may be gone at the end of a block; filled
  // by mayBeFreed().
  mutable Vec<bool, BlockId> is_after_free;

  bool mayBeFreed(BlockId b) const;

  bool isLocalObject(OpId v) const;
  bool isIdentified(OpId v) const;
  bool isBehind(const MemoryRef &a, const MemoryRef &b) const;
  bool mayPointTo(OpId v, uint32_t symbol) const;
  bool mayBeErrno(const MemoryRef &ref) const;
  bool mayReach(OpId op, const MemoryRef &ref) const;

public:
  AliasAnalysis(const ModuleInfo &m, Temp &temp) : m(m), temp(temp) {}
  // The answers stay valid while addresses do not get new uses.
  void init(const Func &f);
  MemoryRef getRef(OpId pointer, uint64_t size, uint32_t tag) const;
  // The memory that a Load or Store accesses.
  MemoryRef getRef(OpId op) const;
  bool mayAliasTags(uint32_t a, uint32_t b) const;
  bool mayAlias(const MemoryRef &a, const MemoryRef &b) const;
  bool pointsToConstantMemory(const MemoryRef &a) const;
  // Whether a load of `a` cannot fault at the end of `b`.
  bool isDereferenceable(const MemoryRef &a, unsigned log_align, BlockId b) const;
  bool isClobber(const Op &def) const {
    return def.opc == Opcode::Store || (isCall(def.opc) && m.calls[def.extra].writes);
  }
  // Whether `op`, a clobber, may write to `ref`.
  bool mayWrite(OpId op, const MemoryRef &ref) const;
  // Whether `op`, a call, may read or write `ref`.
  bool mayAccess(OpId op, const MemoryRef &ref) const;
  // Whether a use of `v`, or of a GEP of it, may give the address away.
  bool isCaptured(OpId v) const;
  // Whether no pointer from elsewhere points to the object `v`.
  bool isUncaptured(OpId v) const;
};

// SSA form of the memory as one variable. A state is the op that made it, or
// phi_bit and the number of a block, or entry.
class MemorySSA {
  Temp &temp;
  const Func *f = nullptr;
  const DomTree *dt = nullptr;
  const AliasAnalysis *aa = nullptr;
  // The state before a clobber.
  Vec<uint32_t, OpId> before;
  // By block; clobber_ends: the end of the range of each.
  Vec<OpId> clobbers;
  Vec<uint32_t> clobber_ends;
  // Indexed by the numbers of the dominator tree.
  Vec<uint32_t> in, out;
  Vec<uint32_t> worklist, visited_phis;

  bool isInvariantIn(OpId v, uint32_t block) const;
  uint32_t skipPhi(uint32_t state, const MemoryRef &ref, unsigned &budget);

public:
  static constexpr uint32_t phi_bit = 1u << 31, entry = ~0u, unknown = ~1u;

  explicit MemorySSA(Temp &temp) : temp(temp) {}
  void compute(const Func &f, DomTree &dt, const AliasAnalysis &aa);
  // The block of the write or phi.
  uint32_t blockOf(uint32_t state) const {
    if (state == entry)
      return 0;
    return state & phi_bit ? state & ~phi_bit : dt->number[(*f)[OpId(state)].block];
  }
  uint32_t stateAt(uint32_t block) const { return in[block]; }
  uint32_t stateAfter(uint32_t block) const { return out[block]; }
  // The latest state before `state`, or itself, in which `ref` may have been
  // written.
  uint32_t findClobber(uint32_t state, const MemoryRef &ref);
};
} // namespace miniopt
