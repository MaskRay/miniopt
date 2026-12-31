//===- DebugRecord.cpp - Where the variables of the source are ------------===//
#include "IR/IR.h"

namespace miniopt {
template <class T, class Id> static T &grownTo(Arena &arena, Vec<T, Id> &a, Id i, T none) {
  while (a.size() <= uint32_t(i))
    a.push(arena, none);
  return a[i];
}

bool DebugRecord::limitTo(uint64_t begin, uint64_t end) {
  uint64_t from = offset, to = from + (is_indirect ? 8 : fragment_size ? (fragment_size + 7) / 8 : end);
  if (begin >= to || end <= from)
    return false;
  uint64_t part_begin = std::max(begin, from), part_end = std::min(end, to);
  if (is_indirect)
    return part_end - part_begin == 8;
  uint32_t skipped = (part_begin - from) * 8, size = (part_end - part_begin) * 8;
  fragment_size = fragment_size ? std::min(size, fragment_size - skipped) : size;
  fragment_begin += skipped;
  offset = part_begin;
  return true;
}

// Appends `list` to the records of a place.
void Func::appendRecords(RecordList list, OpId after, BlockId b) {
  bool is_start = after == OpId::None || op_pool[after].opc == Opcode::Phi;
  RecordList &to = is_start ? grownTo(*arena, records_at_start, b, {}) : grownTo(*arena, records_after_op, after, {});
  // insertRecord() does not know the list.
  while (to.first != ~0u && record_links[to.last].next_in_place != ~0u)
    to.last = record_links[to.last].next_in_place;
  (to.first == ~0u ? to.first : record_links[to.last].next_in_place) = list.first;
  to.last = list.last;
}

// `op` leaves its place.
void Func::moveRecordsUp(OpId op) {
  if (recordsAfter(op) != ~0u)
    appendRecords(std::exchange(records_after_op[op], {}), op_pool[op].prev, op_pool[op].block);
}

void Func::moveRecordsBehind(OpId op) {
  BlockId b = op_pool[op].block;
  if (recordsAt(b) != ~0u)
    appendRecords(std::exchange(records_at_start[b], {}), op, b);
}

void Func::eraseRecords(RecordList &list) {
  for (uint32_t r = list.first; r != ~0u; r = record_links[r].next_in_place)
    records[r].is_erased = true;
  list = {};
}

void Func::linkToValue(uint32_t record) {
  OpId v = records[record].value;
  if (v == OpId::None || isConstant(op_pool[v].opc))
    return;
  uint32_t &first = grownTo(*arena, records_of_value, v, ~0u);
  record_links[record].next_of_value = first;
  first = record;
}

uint32_t Func::addRecord(DebugRecord r, OpId after, BlockId b) {
  if (!r.is_address)
    r.offset += std::exchange(r.pointee_offset, 0);
  uint32_t record = records.push(*arena, r);
  record_links.push(*arena, {~0u, ~0u});
  linkToValue(record);
  appendRecords({record, record}, after, b);
  return record;
}

uint32_t Func::findRecordAtEnd(const DebugRecord &r, BlockId b) const {
  uint32_t found = ~0u;
  auto find_last = [&](uint32_t list) {
    for (uint32_t i = list; i != ~0u; i = record_links[i].next_in_place)
      if (!records[i].is_erased && records[i].overlaps(r))
        found = i;
    return found != ~0u;
  };
  // More ops are rare, and only the variable is lost.
  for (unsigned limit = 500; limit; b = preds(b)[0]) {
    for (OpId op = last(b); op != OpId::None && op_pool[op].opc != Opcode::Phi; op = prev(op))
      if (!--limit || find_last(recordsAfter(op)))
        return found;
    if (find_last(recordsAt(b)) || numPreds(b) != 1)
      return found;
  }
  return found;
}

void Func::insertRecord(const DebugRecord &r, uint32_t i) {
  uint32_t record = records.push(*arena, r);
  uint32_t next = record_links[i].next_in_place;
  record_links.push(*arena, {next, ~0u});
  record_links[i].next_in_place = record;
  linkToValue(record);
}

void Func::findRecordBlocks(Temp &temp, Vec<BlockId> &block_of) const {
  block_of.assign(temp, records.size(), BlockId::None);
  auto visit = [&](uint32_t list, BlockId b) {
    for (uint32_t r = list; r != ~0u; r = record_links[r].next_in_place)
      block_of[r] = b;
  };
  for (uint32_t b = 0; b != records_at_start.size(); ++b)
    visit(records_at_start[BlockId(b)].first, BlockId(b));
  for (uint32_t i = 0; i != records_after_op.size(); ++i)
    visit(records_after_op[OpId(i)].first, op_pool[OpId(i)].block);
}

void Func::moveRecords(OpId from, OpId to) {
  changeRecordsOf(from, [=](uint32_t) { return to; });
}

// `op` is erased: its records can often be based on its operand.
void Func::salvageRecords(OpId op) {
  if (uint32_t(op) >= records_of_value.size() || records_of_value[op] == ~0u)
    return;
  const Op &def = op_pool[op];
  OpId base = OpId::None;
  uint64_t offset = 0;
  auto is_const = [&](OpId v) { return op_pool[v].opc == Opcode::ConstInt; };
  switch (def.opc) {
  case Opcode::Add:
  case Opcode::Sub:
  case Opcode::GEP:
    if (is_const(operand(op, 1))) {
      base = operand(op, 0);
      offset = constBits(operand(op, 1));
      if (def.opc == Opcode::GEP)
        offset *= def.extra;
      else if (def.opc == Opcode::Sub)
        offset = -offset;
    }
    break;
  case Opcode::PtrToInt:
  case Opcode::IntToPtr:
  case Opcode::Trunc: // The bridge compares the size with that of the variable.
    base = operand(op, 0);
    break;
  default:
    break;
  }
  for (uint32_t r = records_of_value[op]; r != ~0u; r = record_links[r].next_of_value)
    records[r].offset += offset;
  moveRecords(op, base);
}

void Func::takeAddressRecords(OpId v, Vec<DebugRecord> &taken) {
  if (uint32_t(v) >= records_of_value.size())
    return;
  const uint32_t first = taken.size();
  for (uint32_t r = records_of_value[v]; r != ~0u; r = record_links[r].next_of_value)
    if (DebugRecord &record = records[r]; !record.is_erased && (record.is_address || record.is_home)) {
      DebugRecord variable = record;
      record.is_erased = true;
      variable.is_indirect &= record.is_address;
      variable.is_home = false;
      auto is_same = [&](const DebugRecord &x) { return x.isSameFragment(record); };
      if (record.is_address || std::none_of(taken.begin() + first, taken.end(), is_same))
        taken.push(temp(), variable);
    }
}
} // namespace miniopt
