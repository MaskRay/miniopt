//===- MemoryRecords.cpp - Variables whose stores are gone ----------------===//
// If a pass erases or sinks a store, the slot does not have the value of the variable from there on. recordLostStore()
// adds a debug record with the stored value. After all passes, MemoryRecords adds records where the slot has the value
// again.
#include "Passes/Passes.h"
#include <algorithm>
#include <bit>

namespace miniopt {
void recordLostStore(Func &f, const ModuleInfo &m, OpId op) {
  if (!f.hasRecords())
    return;
  const bool is_store = f[op].opc == Opcode::Store;
  OpId object = f.operand(op, is_store), value = is_store ? f.operand(op, 0) : OpId::None;
  uint64_t begin = 0, size = 0;
  bool is_known = true;
  if (is_store)
    size = m.types[f[value].type].accessSize();
  else if (const OpId length = f.operand(op, 2); f[length].opc == Opcode::ConstInt)
    size = f.constBits(length);
  else
    is_known = false;
  for (; f[object].opc == Opcode::GEP; object = f.operand(object, 0)) {
    const OpId index = f.operand(object, 1);
    is_known &= f[index].opc == Opcode::ConstInt;
    if (is_known)
      begin += f.constBits(index) * f[object].extra;
  }
  if (f[object].opc != Opcode::Alloca)
    return;
  f.forEachRecordOf(object, [&](uint32_t i) {
    DebugRecord r = f.record(i);
    if (r.is_erased || !(r.is_address || r.is_indirect))
      return;
    const bool is_pointer = r.is_address && r.is_indirect, is_home = r.is_address || r.is_home;
    r.is_address = r.is_home = false;
    r.is_indirect = is_pointer;
    if (is_known && !r.limitTo(begin, begin + size))
      return;
    const bool has_value = is_known && is_home && !is_pointer && r.offset == begin && value != OpId::None &&
                           m.types[f[value].type].bits >= r.fragment_size;
    r.value = has_value ? value : OpId::None;
    r.offset = r.pointee_offset = 0;
    r.is_indirect = false;
    bool is_there = false;
    // The last record behind the store that says that the variable is in memory, or ~0u. It holds only because of the
    // store, so the new record goes behind it.
    uint32_t in_memory = ~0u;
    f.forEachRecord(f.recordsAfter(op), [&](const DebugRecord &x) {
      if ((x.is_address || x.is_indirect) && x.value == object && x.overlaps(r)) {
        in_memory = &x - f.allRecords().data();
        is_there = false;
      } else {
        is_there |= x.isSameFragment(r);
      }
    });
    if (is_there)
      return;
    if (in_memory != ~0u)
      f.insertRecord(r, in_memory);
    else
      f.prependRecord(r, op, f[op].block);
  });
}

// Finds the variables that have records in memory as well as records with a value, and splits the former into parts,
// each of which is in memory as a whole or not at all.
void MemoryRecords::findParts(Func &f) {
  enum : uint8_t { InMemory = 1, HasValue = 2, Both = 3 };
  Vec<uint8_t> kinds;
  kinds.assign(temp, f.numInstances(), 0);
  auto is_home = [](const DebugRecord &r) { return r.is_home || (r.is_address && !r.is_indirect); };
  bool any = false;
  for (const DebugRecord &r : f.allRecords())
    if (!r.is_erased)
      any |= (kinds[r.instance] |= is_home(r) ? InMemory : HasValue) == Both;
  if (!any)
    return;
  // A part of the variable begins or ends at byte `at`.
  struct Cut {
    uint32_t instance, at;
    auto operator<=>(const Cut &) const = default;
  };
  Vec<Cut> cuts;
  for (const DebugRecord &r : f.allRecords())
    if (!r.is_erased && kinds[r.instance] == Both && !is_home(r) && r.fragment_size) {
      cuts.push(temp, {r.instance, r.fragment_begin / 8});
      cuts.push(temp, {r.instance, (r.fragment_begin + r.fragment_size + 7) / 8});
    }
  std::ranges::sort(cuts);
  Cut *cuts_end = std::unique(cuts.begin(), cuts.end());
  parts_of_instance.assign(temp, f.numInstances(), ~0u);
  const uint32_t num_records = f.allRecords().size();
  for (uint32_t i = 0; i != num_records; ++i) {
    const DebugRecord r = f.record(i);
    if (r.is_erased || kinds[r.instance] != Both || !is_home(r) || r.value == OpId::None ||
        f[r.value].opc != Opcode::Alloca)
      continue;
    f.record(i).is_erased = true;
    DebugRecord whole = r;
    whole.is_address = whole.is_indirect = whole.is_home = false;
    // The size of a variable-length array is not known, so no store writes all of it.
    const bool has_size = r.fragment_size || !f[r.value].numOperands();
    const uint64_t start = r.offset - r.fragment_begin / 8, end = r.fragment_size
                                                                      ? r.offset + (r.fragment_size + 7) / 8
                                                                      : m.types[TypeId(f[r.value].extra)].size;
    uint64_t begin = r.offset;
    auto add = [&](uint64_t to) {
      DebugRecord part = whole;
      if ((begin != r.offset || to != end) && !part.limitTo(begin, to))
        return;
      part.is_indirect = part.is_home = true;
      f.insertRecord(part, i);
      uint32_t p = parts_of_instance[r.instance];
      while (p != ~0u && !(parts[p].record.isSameFragment(part) && parts[p].record.value == part.value))
        p = parts[p].next_of_instance;
      if (p == ~0u) {
        p = parts.push(temp, {part, begin, has_size ? to - begin : 0, parts_of_instance[r.instance]});
        parts_of_instance[r.instance] = p;
      }
      begin = to;
    };
    for (Cut *c = std::upper_bound(cuts.begin(), cuts_end, Cut{r.instance, r.fragment_begin / 8});
         has_size && c != cuts_end && c->instance == r.instance && start + c->at < end; ++c)
      add(start + c->at);
    add(end);
  }
}

static void setBit(Vec<uint64_t> &words, uint32_t i, bool value) {
  uint64_t &w = words[i / 64];
  w = value ? w | uint64_t(1) << (i % 64) : w & ~(uint64_t(1) << (i % 64));
}

// Updates `lost` from the start of `b` to its end. If `adds`, adds a record where a part is in memory again, and one
// without a value where a part may have changed.
void MemoryRecords::visit(Func &f, BlockId b, bool adds) {
  auto apply = [&](uint32_t list) {
    f.forEachRecord(list, [&](const DebugRecord &r) {
      for (uint32_t p = parts_of_instance[r.instance]; p != ~0u; p = parts[p].next_of_instance)
        if (parts[p].record.overlaps(r))
          setBit(lost, p, !(r.is_home && r.value == parts[p].record.value));
    });
  };
  auto part_record = [&](uint32_t p, bool is_in_memory) {
    DebugRecord r = parts[p].record;
    if (!is_in_memory) {
      r.value = OpId::None;
      r.offset = 0;
      r.is_indirect = r.is_home = false;
    }
    return r;
  };
  apply(f.recordsAt(b));
  for (OpId op = f.first(b); op != OpId::None; op = f.next(op)) {
    if (aa.isClobber(f[op])) {
      const bool is_store = f[op].opc == Opcode::Store;
      const CallInfo *call = is_store ? nullptr : &m.calls[f[op].extra];
      const bool is_intrinsic = call && isMemIntrinsic(call->kind);
      MemoryRef to{OpId::None, 0, 0, OpId::None, 0};
      if (is_store)
        to = aa.getRef(op);
      else if (const OpId n = is_intrinsic ? f.operand(op, 2) : OpId::None;
               is_intrinsic && f[n].opc == Opcode::ConstInt)
        to = aa.getRef(f.operand(op, 0), f.constBits(n), 0);
      // Skip calls that read memory: a pass erases or sinks a store only if nothing reads its memory before the next
      // write, so such a call does not access it.
      for (uint32_t w = 0; w != lost.size() && !(call && !is_intrinsic && call->reads); ++w)
        for (uint64_t bits = lost[w]; bits; bits &= bits - 1) {
          const uint32_t p = 64 * w + std::countr_zero(bits);
          const Part &part = parts[p];
          const OpId slot = part.record.value;
          if (part.size && to.anchor == slot && to.offset <= int64_t(part.offset) &&
              part.offset + part.size <= to.offset + to.size) {
            setBit(lost, p, false);
            if (adds)
              f.prependRecord(part_record(p, true), op, b);
          } else if (adds && aa.mayWrite(op, {slot, int64_t(part.offset), part.size, slot, 0})) {
            // Put the record before the call, as a debugger may stop in the callee.
            if (call && !is_intrinsic)
              f.addRecord(part_record(p, false), f.prev(op), b);
            else
              f.prependRecord(part_record(p, false), op, b);
          }
        }
    }
    apply(f.recordsAfter(op));
  }
}

bool MemoryRecords::run(Func &f) {
  if (!f.hasRecords())
    return false;
  findParts(f);
  if (parts.empty())
    return false;
  aa.init(f);
  Vec<BlockId> rpo;
  computeRPO(f, temp, rpo);
  const uint32_t num_words = (parts.size() + 63) / 64;
  // By block, `num_words` words each: bit set of the parts that may not be in memory at its start.
  Vec<uint64_t> at_start;
  at_start.assign(temp, f.numBlocks() * num_words, 0);
  auto enter = [&](BlockId b) {
    lost.clear();
    lost.append(temp, std::span<const uint64_t>(&at_start[uint32_t(b) * num_words], num_words));
  };
  for (bool changed = true; changed;) {
    changed = false;
    for (BlockId b : rpo) {
      enter(b);
      visit(f, b, false);
      for (BlockId s : f.succs(b))
        for (uint32_t w = 0; w != num_words; ++w) {
          uint64_t &bits = at_start[uint32_t(s) * num_words + w];
          changed |= (lost[w] & ~bits) != 0;
          bits |= lost[w];
        }
    }
  }
  for (BlockId b : rpo) {
    enter(b);
    visit(f, b, true);
  }
  return true;
}
} // namespace miniopt
