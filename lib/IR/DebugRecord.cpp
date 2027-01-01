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
  uint64_t part_begin = std::max(begin, from), part_end = std::min(end, to);
  if (part_begin >= part_end)
    return false;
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
  // insertRecord() may have added records behind to.last.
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

uint32_t Func::createRecord(DebugRecord r) {
  if (!r.is_address)
    r.offset += std::exchange(r.pointee_offset, 0);
  uint32_t record = records.push(*arena, r);
  ++instances[r.instance].num_records;
  record_links.push(*arena, {~0u, ~0u});
  linkToValue(record);
  return record;
}

uint32_t Func::addRecord(const DebugRecord &r, OpId after, BlockId b) {
  const uint32_t record = createRecord(r);
  appendRecords({record, record}, after, b);
  return record;
}

void Func::eraseUnknownVariables(Temp &temp) {
  Vec<bool> is_known;
  for (const VariableInstance &i : instances)
    is_known.push(temp, i.is_label);
  for (const DebugRecord &r : records)
    is_known[r.instance] |= !r.is_erased && r.value != OpId::None;
  // By inlined call; also set if an op is in a call inlined into it.
  Vec<bool> has_code(temp, inlined_calls.size(), false);
  for (uint32_t b = 0; b != blocks.size(); ++b)
    for (OpId op : ops(BlockId(b)))
      for (uint32_t call = getInlinedLoc(attachments[op].loc).call; call != ~0u && !has_code[call];
           call = getInlinedLoc(inlined_calls[call]).call)
        has_code[call] = true;
  for (uint32_t i = 0; i != instances.size(); ++i)
    if (const uint32_t call = getInlinedLoc(instances[i].loc).call; call != ~0u)
      is_known[i] &= has_code[call];
  for (DebugRecord &r : records)
    r.is_erased |= !is_known[r.instance];
}

void Func::prependRecord(const DebugRecord &r, OpId after, BlockId b) {
  const bool is_start = after == OpId::None || op_pool[after].opc == Opcode::Phi;
  RecordList &list = is_start ? grownTo(*arena, records_at_start, b, {}) : grownTo(*arena, records_after_op, after, {});
  const RecordList others = std::exchange(list, {});
  addRecord(r, after, b);
  if (others.first != ~0u)
    appendRecords(others, after, b);
}

uint32_t Func::findRecordAtEnd(const DebugRecord &r, BlockId b) const {
  uint32_t found = ~0u;
  auto find_last = [&](uint32_t list) {
    for (uint32_t i = list; i != ~0u; i = record_links[i].next_in_place)
      if (!records[i].is_erased && records[i].overlaps(r))
        found = i;
    return found != ~0u;
  };
  // Stop after 500 ops. A longer search is rare, and stopping only loses the value of the variable.
  for (unsigned limit = 500; limit; b = preds(b)[0]) {
    for (OpId op = last(b); op != OpId::None && op_pool[op].opc != Opcode::Phi; op = prev(op))
      if (!--limit || find_last(recordsAfter(op)))
        return found;
    if (find_last(recordsAt(b)) || numPreds(b) != 1)
      return found;
  }
  return found;
}

bool Func::holdsBefore(const DebugRecord &r, BlockId b) const {
  for (uint32_t i = 0; i != numPreds(b); ++i) {
    uint32_t last = findRecordAtEnd(r, preds(b)[i]);
    if (last == ~0u)
      return false;
    const DebugRecord &x = records[last];
    if (x.value != valueFrom(r.value, b, i) || !x.isSameFragment(r) || x.offset != r.offset ||
        x.is_address != r.is_address || x.is_indirect != r.is_indirect || x.is_home != r.is_home)
      return false;
  }
  return true;
}

void Func::forgetRecords(BlockId from, BlockId to, bool is_erased) {
  if (!hasRecords())
    return;
  auto for_each_list = [&](auto fn) {
    fn(recordsAt(from));
    for (OpId op : ops(from))
      fn(recordsAfter(op));
  };
  // The records of `from` go away. A variable without a record elsewhere needs none in `to`.
  if (is_erased)
    for_each_list([&](uint32_t list) {
      for (uint32_t i = list; i != ~0u; i = record_links[i].next_in_place)
        --instances[records[i].instance].num_records;
    });
  for_each_list([&](uint32_t list) {
    for (uint32_t i = list; i != ~0u; i = record_links[i].next_in_place) {
      DebugRecord r = records[i];
      if (r.is_erased || r.is_address || instances[r.instance].is_label || !instances[r.instance].num_records)
        continue;
      bool is_known = false;
      forEachRecord(recordsAt(to), [&](const DebugRecord &x) { is_known |= x.isSameFragment(r); });
      if (is_known)
        continue;
      uint32_t last = findRecordAtEnd(r, from);
      if (last != ~0u && records[last].isSameFragment(r))
        r = records[last];
      const OpId last_value = r.value;
      Opcode opc = r.value == OpId::None ? Opcode::Dead : op_pool[r.value].opc;
      bool holds = (isConstant(opc) || opc == Opcode::Arg || opc == Opcode::Alloca) && holdsBefore(r, to);
      for (OpId phi : phis(to)) {
        if (holds)
          break;
        if (!contains(operands(phi), last_value))
          continue;
        r.value = phi;
        holds = holdsBefore(r, to);
      }
      if (!holds) {
        r.value = OpId::None;
        r.offset = 0;
        r.is_indirect = r.is_home = false;
      }
      // Prepend the record, as the records of `to` may change a part of the variable.
      prependRecord(r, OpId::None, to);
    }
  });
}

void Func::insertRecord(const DebugRecord &r, uint32_t i) {
  uint32_t record = records.push(*arena, r);
  ++instances[r.instance].num_records;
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
