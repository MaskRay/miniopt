//===- SROA.cpp - Split stack slots into parts and promote them -----------===//
#include "Passes/Passes.h"
#include <algorithm>
#include <bit>

namespace miniopt {
// The alignment of an address `offset` bytes after one aligned to
// 1 << `log2`.
static unsigned alignAt(unsigned log2, uint64_t offset) {
  return offset ? std::min<unsigned>(log2, std::countr_zero(offset)) : log2;
}

void SROA::addSlice(Slice s, bool is_struct) {
  if (is_struct) {
    structs.push(temp, s);
    return;
  }
  uint32_t &first = allocas[s.alloca].first_slice;
  s.next = first;
  first = slices.push(temp, s);
}

void SROA::addSlice(OpId op, OpId ptr, uint64_t size, bool is_struct) {
  Pointer p = pointers[ptr];
  if (size == 0 || p.offset + size > allocas[p.alloca].size)
    allocas[p.alloca].keep = true;
  else
    addSlice({p.alloca, p.offset, uint32_t(p.offset + size), op}, is_struct);
}

// `memset` with a constant writes to `slot`. If nothing else does, a copy from the slot is a memset, too:
// memset(slot, 0, n); memcpy(p, slot, n) => memset(p, 0, n)
// Other bytes of the slot, and all before the memset, are undefined. If `memset` is None, the copies are not needed,
// such as those of the padding of a struct whose fields are promoted.
bool SROA::forwardMemset(Func &f, OpId slot, OpId memset) {
  Vec<OpId> addresses, copies;
  addresses.push(temp, slot);
  while (!addresses.empty())
    for (UseRef u : f.uses(addresses.pop())) {
      const Op &def = f[u.user];
      if (def.opc == Opcode::GEP) {
        addresses.push(temp, u.user);
      } else if (def.opc == Opcode::Call) {
        const CallInfo &info = m.calls[def.extra];
        if (isLifetimeMarker(info.kind) || u.user == memset)
          continue;
        if (isMemIntrinsic(info.kind) && u.n == 1 && !f.constBits(f.operand(u.user, 3)))
          copies.push(temp, u.user);
        else if (info.writes || info.mayCapture(u.n))
          return false;
      } else if (def.opc != Opcode::Load || def.flags & Volatile) {
        return false;
      }
    }
  if (memset == OpId::None) {
    for (OpId op : copies)
      f.erase(op);
    return !copies.empty();
  }
  const OpId callee = f.operand(memset, 4), byte = f.operand(memset, 1), is_volatile = f.operand(memset, 3);
  bool changed = false;
  for (OpId op : copies) {
    const OpId to = f.operand(op, 0), length = f.operand(op, 2);
    if (f[to].type != f[slot].type || f[length].type != f[f.operand(memset, 2)].type)
      continue;
    const uint32_t extra = m.getMemIntrinsic(Intrinsic::Memset, m.calls[f[op].extra].dst_align, 0);
    f.change(op, Opcode::Call, 0, {{to, byte, length, is_volatile, callee}}, extra);
    f.attachments[op].meta = 0;
    changed = true;
  }
  return changed;
}

// If the only write to `slot` copies a constant of at least its size, whoever
// reads the slot can read the constant.
bool SROA::replaceByConstant(Func &f, OpId slot) {
  // The bytes that the copy leaves are undefined, and so is what comes before it.
  auto is_copy = [&](UseRef u) {
    const Op &def = f[u.user];
    if (def.opc != Opcode::Call || u.n)
      return false;
    Intrinsic k = m.calls[def.extra].kind;
    return k == Intrinsic::Strcpy || (isMemIntrinsic(k) && !f.constBits(f.operand(u.user, 3)));
  };
  OpId write = OpId::None;
  bool is_copied = false;
  for (UseRef u : f.uses(slot)) {
    if (f[u.user].opc != Opcode::Call)
      continue;
    if (u.n) {
      is_copied |= u.n == 1 && isMemIntrinsic(m.calls[f[u.user].extra].kind);
    } else if (is_copy(u)) {
      if (write != OpId::None)
        return false;
      write = u.user;
    }
  }
  if (write == OpId::None)
    return is_copied && forwardMemset(f, slot, OpId::None);
  const OpId source = f.operand(write, 1);
  if (f[source].opc == Opcode::ConstInt)
    return forwardMemset(f, slot, write);
  if (f[source].opc != Opcode::ConstSymbol)
    return false;
  const SymbolInfo &symbol = m.symbols[f[source].extra];
  const uint64_t offset = f.symbolOffset(source), size = m.types[TypeId(f[slot].extra)].size;
  if (!symbol.is_constant || !size || offset > symbol.size || symbol.size - offset < size)
    return false;
  const unsigned align = alignAt(symbol.align, offset);
  const bool is_aligned = align >= (f[slot].flags & AlignMask);

  Vec<OpId> addresses, loads, copies, erased;
  addresses.push(temp, slot);
  while (!addresses.empty()) {
    OpId ptr = addresses.pop();
    for (UseRef u : f.uses(ptr)) {
      const Op &def = f[u.user];
      if (def.opc == Opcode::GEP) {
        addresses.push(temp, u.user);
      } else if (def.opc == Opcode::Load && !(def.flags & Volatile)) {
        loads.push(temp, u.user);
      } else if (def.opc == Opcode::Call) {
        const CallInfo &info = m.calls[def.extra];
        if (isLifetimeMarker(info.kind)) {
          erased.push(temp, u.user);
        } else if (ptr == slot && is_copy(u)) {
          erased.push(temp, u.user);
          if (f.hasUses(u.user)) // The slot, from strcpy.
            addresses.push(temp, u.user);
        } else if (u.n && isMemIntrinsic(info.kind) && !f.constBits(f.operand(u.user, 3))) {
          copies.push(temp, u.user);
        } else if (info.mayCapture(u.n) || (info.writes && !(u.n && info.kind == Intrinsic::Strcpy)) ||
                   !(is_aligned || isStringFunction(info.kind))) {
          return false;
        }
      } else {
        return false;
      }
    }
  }
  for (OpId op : loads)
    f[op].flags = (f[op].flags & ~AlignMask) | std::min(f[op].flags & AlignMask, align);
  for (OpId op : copies)
    if (const CallInfo info = m.calls[f[op].extra]; info.src_align > align)
      f[op].extra = m.getMemIntrinsic(info.kind, info.dst_align, align);
  for (OpId op : erased) {
    if (f.hasUses(op))
      f.replaceAllUses(op, slot);
    f.erase(op);
  }
  f.replaceAllUses(slot, source);
  return true;
}

// `u` is a use of a pointer into a slot.
void SROA::visit(Func &f, UseRef u) {
  const OpId op = u.user;
  const Op &def = f[op];
  OperandRange operands = f.operands(op);
  const Pointer p = pointers[operands[u.n]];
  switch (def.opc) {
  case Opcode::GEP: {
    int64_t offset = 0;
    if (f[operands[1]].opc != Opcode::ConstInt ||
        __builtin_mul_overflow(int64_t(f.constBits(operands[1])), int64_t(def.extra), &offset) ||
        __builtin_add_overflow(offset, int64_t(p.offset), &offset) || offset < 0 || offset > allocas[p.alloca].size)
      break;
    pointers[op] = {p.alloca, uint32_t(offset)};
    worklist.push(temp, op);
    return;
  }
  case Opcode::Load:
  case Opcode::Store: {
    if ((def.flags & Volatile) || (def.opc == Opcode::Store && !u.n))
      break;
    const TypeInfo &type = m.types[accessedType(f, op)];
    addSlice(op, operands[u.n], type.accessSize(), type.kind == TypeKind::Struct);
    return;
  }
  case Opcode::Call: {
    const CallInfo &info = m.calls[def.extra];
    if (isLifetimeMarker(info.kind))
      return;
    if (!isMemIntrinsic(info.kind) || f[operands[2]].opc != Opcode::ConstInt || f.constBits(operands[2]) >= 1u << 31 ||
        f[operands[3]].opc != Opcode::ConstInt || f.constBits(operands[3]) ||
        pointers[operands[!u.n]].alloca == p.alloca)
      break;
    addSlice(op, operands[u.n], f.constBits(operands[2]), false);
    return;
  }
  case Opcode::Select:
    has_selects = true;
    break;
  default:
    break;
  }
  allocas[p.alloca].keep = true;
}

void SROA::collect(Func &f) {
  pointers.assign(temp, f.numOps(), {});
  allocas.clear();
  slices.clear();
  structs.clear();
  has_selects = false;
  for (OpId slot : mem2reg.slots) {
    uint64_t size = m.types[TypeId(f[slot].extra)].size;
    if (!size || size >= 1u << 31)
      continue;
    pointers[slot] = {allocas.push(temp, {slot, uint32_t(size)}), 0};
    worklist.push(temp, slot);
    while (!worklist.empty())
      for (UseRef u : f.uses(worklist.pop()))
        visit(f, u);
  }
}

// Lets loads use slots instead of a select of them.
bool SROA::speculateLoads(Func &f) {
  bool changed = false;
  for (uint32_t i = 0, n = f.numOps(); i != n; ++i)
    if (const OpId op{i}; f[op].opc == Opcode::Load)
      if (OpId v = speculation.run(f, op); v != OpId::None) {
        f.replaceAllUses(op, v);
        f.erase(op);
        changed = true;
      }
  return changed;
}

// Replaces a load or store of a struct by one for each field.
bool SROA::splitStructs(Func &f) {
  bool changed = false;
  while (!structs.empty()) {
    Slice s = structs.pop();
    if (allocas[s.alloca].keep)
      continue;
    changed = true;
    OpId op = s.op;
    bool is_load = f[op].opc == Opcode::Load;
    OpId ptr = f.operand(op, !is_load);
    TypeId t = accessedType(f, op);
    unsigned align = f[op].flags & AlignMask;
    OpId value = is_load ? f.getConst(Opcode::ConstPoison, t, 0) : f.operand(op, 0);
    for (uint32_t i = 0; i != m.types[t].num_fields; ++i) {
      Field x = m.fields[m.types[t].first_field + i];
      const TypeInfo &type = m.types[x.type];
      OpId field_ptr = offsetPointer(f, op, ptr, x.offset), access;
      uint32_t index = f.addWords({&i, 1});
      if (is_load) {
        access = f.insert(op, Opcode::Load, x.type, alignAt(align, x.offset), {field_ptr});
        value = f.insert(op, Opcode::InsertValue, t, 1, {value, access}, index);
      } else {
        OpId field = f.insert(op, Opcode::ExtractValue, x.type, 1, {value}, index);
        access = f.insert(op, Opcode::Store, f.void_type, alignAt(align, x.offset), {field, field_ptr});
      }
      uint32_t begin = s.begin + x.offset;
      addSlice({s.alloca, begin, uint32_t(begin + type.accessSize()), access}, type.kind == TypeKind::Struct);
    }
    if (is_load)
      f.replaceAllUses(op, value);
    f.erase(op);
  }
  return changed;
}

// Loads and stores that overlap are in one partition. What only memory
// intrinsics access is cut at the borders of those.
void SROA::makePartitions(Func &f, std::span<const Slice> s) {
  partitions.clear();
  for (const Slice &x : s) {
    if (f[x.op].opc == Opcode::Call)
      continue;
    if (partitions.empty() || partitions.back().end <= x.begin)
      partitions.push(temp, {x.begin, x.end, {}, true, false, false, false, OpId::None});
    else
      partitions.back().end = std::max(partitions.back().end, x.end);
  }
  uint32_t num_accessed = partitions.size(), at = 0, next = 0;
  for (const Slice &x : s) {
    if (f[x.op].opc != Opcode::Call)
      continue;
    at = std::max(at, x.begin);
    while (at < x.end) {
      while (next != num_accessed && partitions[next].end <= at)
        ++next;
      if (next != num_accessed && partitions[next].begin <= at) {
        at = partitions[next].end;
        continue;
      }
      uint32_t end = x.end;
      if (next != num_accessed)
        end = std::min(end, partitions[next].begin);
      // Extends the previous gap, or starts one.
      if (partitions.size() > num_accessed && partitions.back().end == at)
        partitions.back().end = end;
      else
        partitions.push(temp, {at, end, {}, true, false, false, false, OpId::None});
      at = end;
    }
  }
  std::ranges::sort(partitions, [](const Partition &a, const Partition &b) { return a.begin < b.begin; });
}

// Whether each access covers `p` with one type or is one element of it, or can
// be made so.
bool SROA::canPromote(Func &f, Partition &p, std::span<const Slice> s) {
  bool stores_smaller_elements = false;
  p.has_elements = false;
  p.written = 0;
  for (const Slice &x : s) {
    if (x.end <= p.begin || x.begin >= p.end)
      continue;
    const Op &def = f[x.op];
    const uint32_t from = 8 * (std::max(x.begin, p.begin) - p.begin), to = 8 * (std::min(x.end, p.end) - p.begin);
    if (def.opc != Opcode::Load && from < 64)
      p.written |= lowBits(std::min(to, 64u)) & ~lowBits(from);
    if (def.opc == Opcode::Call && (x.begin > p.begin || x.end < p.end))
      return false;
    const TypeInfo &t = m.types[p.type];
    if (def.opc == Opcode::Call && t.bits != 8 * (p.end - p.begin))
      return false; // The copy of a value would lose its padding.
    if (def.opc != Opcode::Call) {
      TypeId accessed = accessedType(f, x.op);
      if (x.begin == p.begin && x.end == p.end) {
        if (!mem2reg.canConvert(accessed, p.type))
          return false;
        stores_smaller_elements |= def.opc == Opcode::Store && mem2reg.hasSmallerElements(accessed, p.type);
      } else if (t.kind == TypeKind::Int && t.bits == 8 * (p.end - p.begin)) {
        const TypeInfo &part = m.types[accessed];
        if (part.kind != TypeKind::Int || part.bits != 8 * (x.end - x.begin))
          return false;
        p.has_elements = true;
      } else if (t.kind != TypeKind::Vector || accessed != t.element || (x.begin - p.begin) % m.types[accessed].size) {
        return false;
      } else {
        p.has_elements = true;
      }
    } else if (m.calls[def.extra].kind == Intrinsic::Memset) {
      OpId byte = f.operand(x.op, 1);
      if (f[byte].opc == Opcode::ConstInt) {
        const TypeInfo &e = t.kind == TypeKind::Vector ? m.types[t.element] : t;
        if (e.kind == TypeKind::Ptr && f.constBits(byte))
          return false;
      } else if (f[byte].type != p.type) {
        return false;
      }
    }
  }
  // An integer is poison as a whole, a vector by element.
  return !(stores_smaller_elements && p.has_elements);
}

OpId SROA::offsetPointer(Func &f, OpId before, OpId ptr, uint64_t offset) {
  if (!offset)
    return ptr;
  OpId operands[] = {ptr, getInt(f, m.getIntType(64), offset)};
  OpId gep = f.create(Opcode::GEP, f[ptr].type, InBounds | NSW, operands, 1);
  f.insertBefore(before, gep);
  return gep;
}

// The variables in bytes [begin, end) of the slot are at `value`, or are it.
void SROA::addRecords(Func &f, uint32_t begin, uint32_t end, OpId value, bool is_address, OpId after, BlockId b) {
  for (DebugRecord r : debug_records) {
    // The records of a variable without a #dbg_declare were copied for each new alloca, at their own places.
    if ((is_address && !r.is_address) || !r.limitTo(begin, end))
      continue;
    r.value = is_address || r.offset == begin ? value : OpId::None;
    r.offset = is_address ? r.offset - begin : 0;
    r.is_address = is_address;
    f.addRecord(r, after, b);
  }
}

// Replaces a memory intrinsic by one access for each partition.
void SROA::rewriteMemIntrinsic(Func &f, const Slice &s) {
  OpId op = s.op;
  CallInfo info = m.calls[f[op].extra];
  bool is_memset = info.kind == Intrinsic::Memset;
  bool is_dst = pointer(f.operand(op, 0)).alloca == s.alloca;
  OpId other = f.operand(op, is_dst), length = f.operand(op, 2), is_volatile = f.operand(op, 3),
       callee = f.operand(op, 4);
  unsigned other_align = is_dst ? info.src_align : info.dst_align;
  for (Partition p : partitions) {
    uint32_t begin = std::max(p.begin, s.begin), end = std::min(p.end, s.end);
    if (begin >= end)
      continue;
    if (is_dst && !p.is_read) {
      addRecords(f, begin, end, OpId::None, false, f.prev(op), f[op].block);
      continue;
    }
    uint32_t other_offset = begin - s.begin;
    unsigned part_align = alignAt(f[p.new_alloca].flags & AlignMask, begin - p.begin);
    if (!p.promotable) {
      unsigned o_align = is_memset ? 0 : alignAt(other_align, other_offset);
      OpId part = offsetPointer(f, op, p.new_alloca, begin - p.begin);
      OpId far = is_memset ? other : offsetPointer(f, op, other, other_offset);
      OpId size = getInt(f, f[length].type, end - begin);
      f.insert(op, Opcode::Call, f.void_type, 0, {is_dst ? part : far, is_dst ? far : part, size, is_volatile, callee},
               m.getMemIntrinsic(info.kind, is_dst ? part_align : o_align, is_dst ? o_align : part_align));
      continue;
    }
    OpId value;
    if (is_memset) {
      value = other;
      if (f[other].opc == Opcode::ConstInt) {
        const TypeInfo &t = m.types[p.type], &e = t.kind == TypeKind::Vector ? m.types[t.element] : t;
        const uint64_t bits = (f.constBits(other) & 255) * 0x0101010101010101 & lowBits(std::min(e.bits, 64u));
        const Opcode opc = e.kind == TypeKind::Ptr      ? Opcode::ConstNull
                           : t.kind == TypeKind::Vector ? Opcode::ConstSplat
                           : t.kind == TypeKind::Int    ? Opcode::ConstInt
                                                        : Opcode::ConstFP;
        value = f.getConst(opc, p.type, bits);
      }
    } else {
      OpId from = is_dst ? offsetPointer(f, op, other, other_offset) : p.new_alloca;
      value = f.insert(op, Opcode::Load, p.type, is_dst ? alignAt(other_align, other_offset) : part_align, {from});
    }
    f.insert(op, Opcode::Store, f.void_type, is_dst ? part_align : alignAt(other_align, other_offset),
             {value, is_dst ? p.new_alloca : offsetPointer(f, op, other, other_offset)});
  }
  f.erase(op);
}

// Replaces an access of one element by one of the whole vector, or of some
// bytes by one of the whole integer.
void SROA::rewriteElement(Func &f, const Slice &s, const Partition &p) {
  OpId op = s.op;
  TypeId element = accessedType(f, op);
  unsigned align = f[p.new_alloca].flags & AlignMask;
  OpId whole = f.insert(op, Opcode::Load, p.type, align, {p.new_alloca});
  if (m.types[p.type].kind == TypeKind::Int) {
    uint32_t shift = 8 * (s.begin - p.begin);
    auto binary = [&](Opcode opc, OpId x, uint64_t y) {
      return f.insert(op, opc, p.type, 0, {x, getInt(f, p.type, y)});
    };
    if (f[op].opc == Opcode::Load) {
      OpId v = shift ? binary(Opcode::LShr, whole, shift) : whole;
      f.replaceAllUses(op, f.insert(op, Opcode::Trunc, element, 0, {v}));
    } else {
      // Poison in one part must not reach the others.
      OpId v = f.operand(op, 0);
      v = f.insert(op, Opcode::Freeze, element, 0, {v});
      v = f.insert(op, Opcode::ZExt, p.type, 0, {v});
      if (shift)
        v = binary(Opcode::Shl, v, shift);
      if (const uint64_t rest = p.written & ~(lowBits(m.types[element].bits) << shift)) {
        whole = f.insert(op, Opcode::Freeze, p.type, 0, {whole});
        v = f.insert(op, Opcode::Or, p.type, 0, {binary(Opcode::And, whole, rest), v});
      }
      f.insert(op, Opcode::Store, f.void_type, align, {v, p.new_alloca});
    }
    f.erase(op);
    return;
  }
  OpId index = getInt(f, m.getIntType(64), (s.begin - p.begin) / m.types[element].size);
  if (f[op].opc == Opcode::Load) {
    f.replaceAllUses(op, f.insert(op, Opcode::ExtractElement, element, 0, {whole, index}));
  } else {
    whole = f.insert(op, Opcode::InsertElement, p.type, 0, {whole, f.operand(op, 0), index});
    f.insert(op, Opcode::Store, f.void_type, align, {whole, p.new_alloca});
  }
  f.erase(op);
}

// `s`: all accesses, by increasing begin.
bool SROA::split(Func &f, uint32_t a, std::span<const Slice> s) {
  makePartitions(f, s);
  bool any_promotable = false, any_elements = false, has_intrinsic = false;
  for (Partition &p : partitions) {
    bool has_whole = false; // An access of the whole partition.
    for (const Slice &x : s) {
      if (x.begin >= p.end || x.end <= p.begin)
        continue;
      const Op &def = f[x.op];
      if (def.opc == Opcode::Call) {
        has_intrinsic = true;
        p.is_read |= pointer(f.operand(x.op, 0)).alloca != a;
        continue;
      }
      p.is_read |= def.opc == Opcode::Load;
      has_whole |= x.begin == p.begin && x.end == p.end;
      // A vector of the whole partition may also have accesses of elements.
      TypeId t = accessedType(f, x.op);
      if (!p.has_type || (x.begin == p.begin && x.end == p.end && m.types[t].kind == TypeKind::Vector)) {
        p.has_type = true;
        p.type = t;
      }
    }
    uint32_t size = p.end - p.begin;
    if (!p.has_type && size <= 8 && std::has_single_bit(size)) {
      p.has_type = true;
      p.type = m.getIntType(size * 8);
    }
    p.promotable = p.has_type && canPromote(f, p, s);
    if (!p.promotable && has_whole && size <= 8) {
      p.type = m.getIntType(size * 8);
      p.promotable = canPromote(f, p, s);
    }
    any_promotable |= p.promotable;
    any_elements |= p.promotable && p.has_elements;
  }
  bool whole = partitions.size() == 1 && partitions[0].end - partitions[0].begin == allocas[a].size;
  bool any_read = false;
  for (const Partition &p : partitions)
    any_read |= p.is_read;
  if (whole && any_read && !(any_promotable && has_intrinsic) && !any_elements)
    return false; // mem2reg handles it, or nothing does.

  OpId old = allocas[a].op;
  for (Partition &p : partitions) {
    if (!p.is_read)
      continue;
    TypeId t = p.promotable ? p.type : m.getBytesType(p.end - p.begin);
    p.new_alloca = f.create(Opcode::Alloca, f[old].type, alignAt(f[old].flags & AlignMask, p.begin), {}, uint32_t(t));
    f.insertBefore(old, p.new_alloca);
  }
  debug_records.clear();
  if (f.hasRecords()) {
    f.forEachRecordOf(old, [&](uint32_t i) {
      const DebugRecord r = f.record(i);
      for (const Partition &p : partitions)
        if (DebugRecord part = r; !r.is_erased && r.is_home && p.is_read) {
          part.is_indirect = false;
          if (!part.limitTo(p.begin, p.end))
            continue;
          part.is_indirect = true;
          part.value = p.new_alloca;
          part.offset -= p.begin;
          f.insertRecord(part, i);
        }
    });
    f.takeAddressRecords(old, debug_records);
  }
  for (const Partition &p : partitions)
    if (p.is_read)
      addRecords(f, p.begin, p.end, p.new_alloca, true, old, f[old].block);
  for (const Slice &x : s) {
    if (f[x.op].opc == Opcode::Call) {
      // The other side may be the use of another alloca.
      for (uint32_t i = 0; i != 2; ++i)
        if (Pointer origin = pointer(f.operand(x.op, i)); origin.alloca != ~0u)
          allocas[origin.alloca].locked = true;
      rewriteMemIntrinsic(f, x);
      continue;
    }
    const Partition *p = &partitions[0];
    while (p->end <= x.begin)
      ++p;
    if (!p->is_read) { // A store.
      addRecords(f, x.begin, x.end, f.operand(x.op, 0), false, f.prev(x.op), f[x.op].block);
      f.erase(x.op);
    } else if (p->promotable && x.end - x.begin != p->end - p->begin)
      rewriteElement(f, x, *p);
    else
      f.setOperand(x.op, f[x.op].opc == Opcode::Store, offsetPointer(f, x.op, p->new_alloca, x.begin - p->begin));
  }
  return true;
}

bool SROA::splitAll(Func &f, bool &again) {
  collect(f);
  if (has_selects && speculateLoads(f))
    return true;
  bool changed = splitStructs(f);
  for (uint32_t a = 0; a != allocas.size(); ++a) {
    if (allocas[a].keep || allocas[a].first_slice == ~0u)
      continue;
    if (allocas[a].locked) {
      again = true;
      continue;
    }
    slot_slices.clear();
    for (uint32_t i = allocas[a].first_slice; i != ~0u; i = slices[i].next)
      slot_slices.push(temp, slices[i]);
    std::ranges::sort(slot_slices, [](const Slice &a, const Slice &b) {
      return a.begin != b.begin ? a.begin < b.begin : a.op < b.op;
    });
    changed |= split(f, a, slot_slices);
  }
  return changed;
}

bool SROA::run(Func &f) {
  if (!f.numAllocas())
    return false;
  dt.require(f);
  bool changed = false;
  // Most slots are scalars that need no split.
  for (bool again = true; again;) {
    again = mem2reg.run(f, dt);
    changed |= again;
    if (mem2reg.slots.empty())
      break;
    for (OpId slot : mem2reg.slots)
      changed |= replaceByConstant(f, slot);
    // A slot that held the address of another one no longer lets it escape.
    if (splitAll(f, again)) {
      changed = again = true;
      // Pointers into a slot that is gone would keep it from being promoted.
      f.removeDead(m);
    }
  }
  if (changed)
    f.removeDead(m);
  return changed;
}
} // namespace miniopt
