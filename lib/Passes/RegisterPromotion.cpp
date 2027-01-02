//===- RegisterPromotion.cpp - Keep stored values of loops in registers ---===//
#include "Passes/Passes.h"
#include <algorithm>

namespace miniopt {
// Whether each iteration and each way out of the loop runs block `n`.
bool RegisterPromotion::isAlwaysRun(const Func &f, uint32_t loop, uint32_t n) const {
  uint32_t h = li.loops[loop].header;
  for (BlockId p : f.preds(dt.rpo[h]))
    if (li.contains(loop, p) && !dt.dominates(n, dt.number[p]))
      return false;
  for (uint32_t x = h; x != dt.rpo.size(); ++x)
    if (li.contains(loop, x) && !dt.dominates(n, x))
      for (BlockId s : f.succs(dt.rpo[x]))
        if (!li.contains(loop, s))
          return false;
  return true;
}

// Which accesses of the memory that the store accesses[at] writes can use a
// value instead. Finds all of them, the members, and the alignment.
RegisterPromotion::Kind RegisterPromotion::canPromote(const Func &f, uint32_t loop, uint32_t at, bool may_stop) {
  OpId store = accesses[at].op;
  OpId ptr = f.operand(store, 1);
  if (li.contains(loop, f, ptr))
    return Kind::None;
  MemoryRef ref = aa.getRef(store);
  TypeId type = accessedType(f, store);
  members.clear();
  // A store may give the memory another type, so this one must not move past
  // another store that only TBAA tells apart. There is one before it:
  bool is_after_store = false;
  bool is_read = false, has_load = false;
  for (uint32_t i = 0; i != accesses.size(); ++i) {
    OpId op = accesses[i].op;
    if (op == OpId::None)
      continue;
    if (!isAccess(f[op])) {
      if (aa.isClobber(f[op]) && aa.mayWrite(op, ref))
        return Kind::None;
      is_read = is_read || aa.mayAccess(op, ref);
      continue;
    }
    MemoryRef other = aa.getRef(op);
    if (other.anchor == ref.anchor && other.offset == ref.offset && accessedType(f, op) == type &&
        !(f[op].flags & Volatile)) {
      members.push(temp, i);
      has_load |= f[op].opc == Opcode::Load;
      continue;
    }
    if (aa.mayAlias(other, ref)) {
      if (f[op].opc == Opcode::Store)
        return Kind::None;
      is_read = true;
    }
    other.tag = 0;
    if (f[op].opc == Opcode::Store && aa.mayAlias(other, ref)) {
      is_read |= i > at;
      is_after_store = true;
    }
  }

  if (is_read && !has_load)
    return Kind::None;

  align = f[store].flags & AlignMask;
  bool cannot_fault = aa.isDereferenceable(ref, align, li.getPreheader(loop, f));
  // Nothing else can see the memory.
  if (!is_read && !is_after_store && cannot_fault && aa.isUncaptured(ref.object))
    return Kind::All;
  if (!is_read && !may_stop && isAlwaysRun(f, loop, accesses[at].block))
    return Kind::All;
  if (!has_load)
    return Kind::None;
  if (cannot_fault)
    return Kind::Loads;
  if (!may_stop)
    for (uint32_t i : members)
      if (isAlwaysRun(f, loop, accesses[i].block)) {
        align = f[accesses[i].op].flags & AlignMask;
        return Kind::Loads;
      }
  return Kind::None;
}

// Updates the records of the variables that `store` writes: they are in `slot` while the loop runs, and in memory
// before and after it. Sets debug_records to their records after the loop.
void RegisterPromotion::moveVariables(Func &f, uint32_t loop, OpId store, OpId slot) {
  const MemoryRef ref = aa.getRef(store);
  const bool is_known = ref.anchor == ref.object;
  f.forEachRecordOf(ref.object, [&](uint32_t i) {
    DebugRecord &r = f.record(i);
    DebugRecord part = r;
    const bool is_pointer = r.is_address && r.is_indirect;
    part.is_indirect = is_pointer;
    if (r.is_erased || !(r.is_address || r.is_indirect) ||
        (is_known && !part.limitTo(ref.offset, ref.offset + ref.size)))
      return;
    if (is_pointer) {
      r.is_erased = true;
      return;
    }
    if (r.is_address) {
      r.is_address = false;
      r.is_indirect = r.is_home = true;
    }
    // Without is_home, the variable may be at another address when the loop runs, so its value is not known from there
    // on.
    part.value = r.is_home ? r.value : OpId::None;
    part.is_address = false;
    part.is_indirect = part.is_home = r.is_home;
    if (std::ranges::none_of(debug_records, [&](const DebugRecord &x) { return x.isSameFragment(part); }))
      debug_records.push(temp, part);
    if (i >= record_blocks.size() || !li.contains(loop, record_blocks[i]))
      return;
    // In the loop, the memory does not have the value of this part. Other parts of the variable keep their record.
    if (is_known && r.is_home && part.isSameFragment(r)) {
      r.is_erased = true;
      return;
    }
    part.value = OpId::None;
    part.is_indirect = part.is_home = false;
    f.insertRecord(part, i);
  });
  BlockId b = li.getPreheader(loop, f);
  for (DebugRecord r : debug_records) {
    const bool is_in_slot = is_known && r.is_home;
    r.value = is_in_slot ? slot : OpId::None;
    r.is_address = is_in_slot;
    r.is_indirect = r.is_home = false;
    r.offset = is_in_slot ? r.offset - ref.offset : 0;
    f.addRecord(r, f.prev(f.last(b)), b);
  }
}

// Lets the members use a slot, which mem2reg replaces by values. If only loads
// are promoted, the stores write to both.
void RegisterPromotion::promote(Func &f, uint32_t loop, OpId store, Kind kind) {
  if (kind == Kind::All && exits.empty())
    insertExits(f, dt, li, loop, exits);
  OpId ptr = f.operand(store, 1);
  TypeId type = accessedType(f, store);
  uint32_t tag = f[store].extra;
  for (uint32_t i : members)
    if (f[accesses[i].op].extra != tag)
      tag = 0;
  OpId slot = f.create(Opcode::Alloca, f[ptr].type, align, {}, uint32_t(type));
  f.insertBefore(f.first(BlockId(0)), slot);
  auto copy = [&](OpId before, OpId from, OpId to) {
    OpId value = f.create(Opcode::Load, type, align, {&from, 1}, from == ptr ? tag : 0);
    f.insertBefore(before, value);
    OpId operands[] = {value, to};
    OpId copied = f.create(Opcode::Store, f.void_type, align, operands, to == ptr ? tag : 0);
    f.insertBefore(before, copied);
    return copied;
  };
  debug_records.clear();
  if (kind == Kind::All && f.hasRecords())
    moveVariables(f, loop, store, slot);
  copy(f.last(li.getPreheader(loop, f)), ptr, slot);
  if (kind == Kind::All)
    for (BlockId e : exits) {
      OpId copied = copy(firstNonPhi(f, e), slot, ptr);
      for (const DebugRecord &r : debug_records)
        f.addRecord(r, copied, e);
    }
  for (uint32_t i : members) {
    OpId op = accesses[i].op;
    bool is_store = f[op].opc == Opcode::Store;
    if (is_store && kind == Kind::Loads) {
      OpId operands[] = {f.operand(op, 0), slot};
      f.insertBefore(op, f.create(Opcode::Store, f.void_type, align, operands));
      continue;
    }
    f.setOperand(op, is_store, slot);
    accesses[i].op = OpId::None;
  }
  ++stats.promoted;
}

bool RegisterPromotion::visit(Func &f, uint32_t loop) {
  if (li.getPreheader(loop, f) == BlockId::None)
    return false;
  bool may_stop = false, has_exit = false;
  accesses.clear();
  for (uint32_t i = li.loops[loop].header; i != li.loops[loop].end; ++i) {
    if (!li.contains(loop, i))
      continue;
    BlockId b = dt.rpo[i];
    for (OpId op : f.ops(b)) {
      const Op &def = f[op];
      may_stop |= mayStop(m, def);
      if (isAccess(def) || (isCall(def.opc) && (m.calls[def.extra].reads || m.calls[def.extra].writes)))
        accesses.push(temp, {op, i});
    }
    for (BlockId s : f.succs(b))
      if (!li.contains(loop, s)) {
        if (f[firstNonPhi(f, s)].opc == Opcode::LandingPad)
          return false;
        has_exit = true;
      }
  }
  // LLVM's licm-mssa-max-acc-promotion.
  if (!has_exit || accesses.size() > 250)
    return false;
  exits.clear();
  bool changed = false;
  // From the last one, so that an exit has them in the order of the loop.
  for (uint32_t i = accesses.size(); i--;)
    if (OpId op = accesses[i].op; op != OpId::None && f[op].opc == Opcode::Store && !(f[op].flags & Volatile))
      if (Kind kind = canPromote(f, loop, i, may_stop); kind != Kind::None) {
        promote(f, loop, op, kind);
        changed = true;
      }
  return changed;
}

bool RegisterPromotion::run(Func &f) {
  bool changed = false;
  // The next round sees what a loop loads and stores for an inner one.
  for (bool again = true; again;) {
    again = false;
    li.require(f, dt);
    has_store.assign(temp, li.loops.size(), false);
    bool any = false;
    for (uint32_t i = 0; i != dt.rpo.size(); ++i)
      if (uint32_t loop = li.loop_of[i]; loop != LoopInfo::none && !has_store[loop])
        for (OpId op : f.ops(dt.rpo[i]))
          if (f[op].opc == Opcode::Store)
            any = has_store[loop] = true;
    if (!any)
      break;
    changed |= insertPreheaders(f, dt, li);
    aa.init(f);
    is_done.assign(temp, li.loops.size(), false);
    if (f.hasRecords())
      f.findRecordBlocks(temp, record_blocks);
    for (uint32_t loop = 0; loop != li.loops.size(); ++loop) {
      if (has_store[loop] && !is_done[loop] && visit(f, loop))
        again = is_done[loop] = true;
      if (uint32_t p = li.loops[loop].parent; p != LoopInfo::none) {
        has_store[p] |= has_store[loop];
        is_done[p] |= is_done[loop];
      }
    }
    if (again) {
      changed = true;
      dt.compute(f);
      mem2reg.run(f, dt);
    }
  }
  if (changed)
    f.removeDead(m);
  return changed;
}
} // namespace miniopt
