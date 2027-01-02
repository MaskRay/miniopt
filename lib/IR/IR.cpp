//===- IR.cpp -------------------------------------------------------------===//
#include "IR/IR.h"
#include <algorithm>
#include <bit>

namespace miniopt {
const char *getName(Opcode opc) {
  static const char *const names[] = {
#define OP(Name, Text) Text,
#include "IR/Ops.def"
  };
  return names[unsigned(opc)];
}

bool hasVectorRegisters(std::string_view triple, std::string_view features) {
  auto has = [&](std::string_view s) { return features.find(s) != features.npos; };
  if (triple.empty() || triple.starts_with("x86_64"))
    return !has("-sse2");
  return (triple.starts_with("aarch64") || triple.starts_with("arm64")) && !has("-neon");
}

void Func::clear() {
  num_consts = num_args = num_checked = num_erased_blocks = live_allocas = 0;
  forEachPool(*this, [](auto &pool) { pool.clear(); });
  extendOperands(1);
}

size_t Func::bytes() const {
  size_t n = 0;
  forEachPool(*this, [&](auto &pool) { n += pool.bytes(); });
  return n;
}

OpId Func::create(Opcode opc, TypeId type, unsigned flags, std::span<const OpId> operands, uint32_t extra) {
  assert(uint32_t(type) < 1u << 24 && flags < 1u << 12 && operands.size() < 1u << 20);
  Op def;
  def.opc = opc;
  def.type = type;
  def.flags = flags;
  def.operand_count = operands.size();
  def.operands = extendOperands(opc == Opcode::Phi ? capacity(operands.size()) : operands.size());
  def.extra = extra;
  live_allocas += opc == Opcode::Alloca;
  OpId op = op_pool.push(*arena, def);
  attachments.push(*arena, {});
  for (uint32_t i = 0; i != operands.size(); ++i)
    initOperand(op, i, operands[i]);
  return op;
}

OpId Func::createPhi(TypeId type, unsigned flags, uint32_t num_preds) {
  OpId op = create(Opcode::Phi, type, flags, {});
  op_pool[op].operand_count = num_preds;
  op_pool[op].operands = extendOperands(capacity(num_preds));
  std::fill_n(&operand_pool[op_pool[op].operands], num_preds, OpId::None);
  return op;
}

void Func::change(OpId op, Opcode opc, unsigned flags, std::span<const OpId> operands, uint32_t extra) {
  for (uint32_t i = 0; i != op_pool[op].operand_count; ++i)
    removeUse(op_pool[op].operands + i);
  if (operands.size() > op_pool[op].operand_count)
    op_pool[op].operands = extendOperands(operands.size());
  Op &def = op_pool[op];
  def.opc = opc;
  def.flags = flags;
  def.operand_count = operands.size();
  def.extra = extra;
  for (uint32_t i = 0; i != operands.size(); ++i)
    initOperand(op, i, operands[i]);
  attachments[op].meta = 0;
}

void Func::append(BlockId b, OpId op) {
  Block &bb = blocks[b];
  op_pool[op].block = b;
  op_pool[op].prev = bb.last;
  if (bb.last == OpId::None)
    bb.first = op;
  else
    op_pool[bb.last].next = op;
  bb.last = op;
}

OpId Func::appendBr(BlockId b, uint32_t loc) {
  OpId br = create(Opcode::Br, void_type, 0, {});
  attachments[br].loc = loc;
  append(b, br);
  return br;
}

OpId Func::insert(OpId before, Opcode opc, TypeId type, unsigned flags, std::initializer_list<OpId> operands,
                  uint32_t extra) {
  OpId op = create(opc, type, flags, operands, extra);
  attachments[op].loc = attachments[before].loc;
  insertBefore(before, op);
  return op;
}

uint32_t Func::mergeLocs(uint32_t a, uint32_t b) {
  if (a == b || !a || !b)
    return a && b ? a : 0;
  const InlinedLoc merged = mergeLoc(getInlinedLoc(a), b);
  return merged.other_loc || merged.call != ~0u ? addInlinedLoc(merged) : merged.loc;
}

InlinedLoc Func::mergeLoc(InlinedLoc a, uint32_t b) const {
  for (;; a = getInlinedLoc(inlined_calls[a.call])) {
    InlinedLoc y = getInlinedLoc(b);
    while (y.call != a.call && y.call != ~0u)
      y = getInlinedLoc(inlined_calls[y.call]);
    if (y.call != a.call)
      continue;
    if (a.loc != y.loc || y.other_loc)
      a.other_loc = a.other_loc || y.other_loc ? ~0u : y.loc;
    return a;
  }
}

void Func::insertBefore(OpId pos, OpId op) {
  Op &at = op_pool[pos], &new_op = op_pool[op];
  new_op.block = at.block;
  new_op.prev = at.prev;
  new_op.next = pos;
  if (at.prev == OpId::None)
    blocks[at.block].first = op;
  else
    op_pool[at.prev].next = op;
  at.prev = op;
}

void Func::unlink(OpId op) {
  Op &def = op_pool[op];
  assert(def.block != BlockId::None);
  if (hasRecords()) [[unlikely]]
    moveRecordsUp(op);
  Block &bb = blocks[def.block];
  (def.prev == OpId::None ? bb.first : op_pool[def.prev].next) = def.next;
  (def.next == OpId::None ? bb.last : op_pool[def.next].prev) = def.prev;
  def.block = BlockId::None;
}

void Func::replaceAllUses(OpId old, OpId new_op) {
  assert(old != new_op);
  if (hasRecords()) [[unlikely]]
    moveRecords(old, new_op);
  bool is_const = isConstant(op_pool[new_op].opc);
  uint32_t first = op_pool[old].first_use, last = 0;
  for (uint32_t s = first; s;) {
    operand_pool[s] = new_op;
    last = s;
    s = use_pool[s].next;
    if (is_const)
      use_pool[last].prev = use_pool[last].next = 0;
  }
  op_pool[old].first_use = 0;
  unused.push(*arena, old);
  if (is_const || !last)
    return;
  uint32_t &head = op_pool[new_op].first_use;
  use_pool[last].next = head;
  use_pool[head].prev = last;
  head = first;
}

// Slot `to` is free.
void Func::moveUse(uint32_t from, uint32_t to) {
  OpId v = operand_pool[to] = operand_pool[from];
  Use u = use_pool[to] = use_pool[from];
  if (isConstant(op_pool[v].opc))
    return;
  (u.prev ? use_pool[u.prev].next : op_pool[v].first_use) = to;
  use_pool[u.next].prev = to;
}

void Func::erase(OpId op) {
  if (hasRecords()) [[unlikely]]
    salvageRecords(op);
  remove(op);
}

void Func::remove(OpId op) {
  for (uint32_t i = 0; i != op_pool[op].operand_count; ++i)
    removeUse(op_pool[op].operands + i);
  unlink(op);
  live_allocas -= op_pool[op].opc == Opcode::Alloca;
  op_pool[op].opc = Opcode::Dead;
}

void Func::removeDead(const ModuleInfo &m) {
  // Passes erase many of these ops themselves. Whether they did is hard to
  // predict, so the first round has no branch for it.
  uint32_t n = unused.size(), num_kept = 0;
  unused.extend(*arena, op_pool.size() - num_checked);
  for (; num_checked != op_pool.size(); ++num_checked)
    unused[n++] = OpId(num_checked);
  for (OpId op : unused) {
    unused[num_kept] = op;
    num_kept += uint32_t(!op_pool[op].first_use) & uint32_t(op_pool[op].block != BlockId::None);
  }
  unused.shrink(num_kept);
  while (!unused.empty()) {
    OpId op = unused.pop();
    if (!hasUses(op) && op_pool[op].block != BlockId::None && isRemovable(m, op_pool[op]))
      erase(op);
  }
}

bool Func::checkUses(OpId v, uint32_t count) const {
  uint32_t n = 0, prev = 0;
  for (uint32_t s = op_pool[v].first_use; s; prev = s, s = use_pool[s].next, ++n) {
    const Op &user = op_pool[use_pool[s].user];
    if (operand_pool[s] != v || use_pool[s].prev != prev || s - user.operands >= user.operand_count)
      return false;
  }
  return n == count;
}

void Func::setSuccs(BlockId b, BlockRange succs) {
  Block &bb = blocks[b];
  if (succs.size() > bb.num_succs)
    bb.succs = extendBlocks(succs.size());
  bb.num_succs = succs.size();
  std::copy(succs.begin(), succs.end(), block_pool.begin() + bb.succs);
}

void Func::linkPreds() {
  for (Block &bb : blocks)
    for (BlockId s : block_pool.slice(bb.succs, bb.num_succs))
      ++blocks[s].num_preds;
  for (Block &bb : blocks)
    bb.preds = extendBlocks(capacity(std::exchange(bb.num_preds, 0)));
  for (uint32_t b = 0; b != blocks.size(); ++b)
    for (uint32_t i = 0; i != numSuccs(BlockId(b)); ++i) {
      BlockId s = succs(BlockId(b))[i];
      setPred(s, blocks[s].num_preds++, {BlockId(b), i});
    }
}

bool Func::orderPreds(BlockId b, BlockRange order) {
  if (std::ranges::equal(order, preds(b)))
    return true;
  if (order.size() != numPreds(b))
    return false;
  // By block, as the predecessors are now.
  Vec<uint64_t> places;
  Vec<Edge> edges;
  for (uint32_t i = 0; i != order.size(); ++i) {
    places.push(temp(), uint64_t(order[i]) << 32 | i);
    edges.push(temp(), predEdge(b, i));
  }
  std::ranges::sort(places);
  for (uint32_t i = 0; i != order.size(); ++i) {
    if (uint32_t(edges[i].block) != places[i] >> 32)
      return false;
    setPred(b, uint32_t(places[i]), edges[i]);
  }
  return true;
}

void Func::keepSuccs(BlockId b, std::span<const uint32_t> kept) {
  for (uint32_t i = 0; i != numSuccs(b); ++i)
    if (!contains(kept, i))
      removePred(succs(b)[i], predIndex(b, i));
  assert(kept.size() <= 2);
  BlockId to[2];
  uint32_t at[2];
  for (uint32_t i = 0; i != kept.size(); ++i)
    to[i] = succs(b)[kept[i]], at[i] = predIndex(b, kept[i]);
  for (uint32_t i = 0; i != kept.size(); ++i)
    setPred(to[i], at[i], {b, i});
  blocks[b].num_succs = kept.size();
}

void Func::removeCase(BlockId b, uint32_t i) {
  Op &switch_op = op_pool[last(b)];
  assert(switch_op.opc == Opcode::Switch && isConstant(op_pool[operand(last(b), i)].opc)); // It has no use to move.
  removePred(succs(b)[i], predIndex(b, i));
  for (uint32_t j = i; j + 1 != numSuccs(b); ++j)
    setPred(succs(b)[j + 1], predIndex(b, j + 1), {b, j});
  --blocks[b].num_succs;
  std::span<OpId> operands = operand_pool.slice(switch_op.operands, switch_op.operand_count--);
  std::copy(operands.begin() + i + 1, operands.end(), operands.begin() + i);
}

void Func::setPreds(BlockId b, std::span<const Edge> preds) {
  blocks[b].preds = extendBlocks(capacity(preds.size()));
  blocks[b].num_preds = preds.size();
  for (uint32_t i = 0; i != preds.size(); ++i)
    setPred(b, i, preds[i]);
}

void Func::addPred(BlockId b, Edge e, uint32_t like) {
  Block &bb = blocks[b];
  uint32_t num = bb.num_preds++;
  bool is_full = capacity(num) == num;
  for (OpId op = bb.first; op_pool[op].opc == Opcode::Phi; op = op_pool[op].next) {
    uint32_t begin = op_pool[op].operands;
    if (is_full) {
      uint32_t new_begin = extendOperands(capacity(num + 1));
      for (uint32_t i = 0; i != num; ++i)
        moveUse(begin + i, new_begin + i);
      op_pool[op].operands = begin = new_begin;
    }
    addUse(begin + num, op, operand_pool[begin + like]);
    op_pool[op].operand_count = num + 1;
  }
  if (is_full) {
    uint32_t new_begin = extendBlocks(capacity(num + 1));
    std::copy_n(block_pool.begin() + bb.preds, num, block_pool.begin() + new_begin);
    std::copy_n(edge_pool.begin() + bb.preds, num, edge_pool.begin() + new_begin);
    bb.preds = new_begin;
  }
  setPred(b, num, e);
}

void Func::removePred(BlockId b, uint32_t i) {
  uint32_t end = blocks[b].num_preds - 1;
  if (i != end) {
    Edge e = predEdge(b, end);
    assert(succs(e.block)[e.index] == b && predIndex(e.block, e.index) == end);
    setPred(b, i, e);
  }
  blocks[b].num_preds = end;
  for (OpId op = blocks[b].first; op != OpId::None && op_pool[op].opc == Opcode::Phi; op = op_pool[op].next) {
    uint32_t begin = op_pool[op].operands;
    removeUse(begin + i);
    if (i != end)
      moveUse(begin + end, begin + i);
    op_pool[op].operand_count = end;
  }
}

void Func::bypassPred(BlockId b, uint32_t i) {
  BlockId empty = preds(b)[i];
  assert(blocks[empty].num_preds);
  for (uint32_t j = 1; j != blocks[empty].num_preds; ++j)
    addPred(b, predEdge(empty, j), i, [&](OpId v) { return valueFrom(v, empty, j); });
  for (OpId op : phis(b))
    setOperand(op, i, valueFrom(operand(op, i), empty, 0));
  setPred(b, i, predEdge(empty, 0));
}

BlockId Func::splitPreds(BlockId b, const Vec<bool> &is_moved) {
  Vec<Edge> kept, moved;
  Vec<OpId> values;
  BlockId new_block = addBlock();
  kept.push(temp(), {new_block, 0});
  for (uint32_t i = 0; i != is_moved.size(); ++i)
    (is_moved[i] ? moved : kept).push(temp(), predEdge(b, i));
  setSuccs(new_block, {b});
  setPreds(new_block, moved);
  for (uint32_t i = 0; i != kept.size(); ++i)
    setPred(b, i, kept[i]);
  blocks[b].num_preds = kept.size();

  for (OpId op : phis(b)) {
    values.clear();
    for (uint32_t i = 0; i != is_moved.size(); ++i) {
      removeUse(op_pool[op].operands + i);
      values.push(temp(), operand(op, i));
    }
    OpId phi = OpId::None;
    if (moved.size() != 1) {
      phi = createPhi(op_pool[op].type, op_pool[op].flags, moved.size());
      append(new_block, phi);
    }
    uint32_t in = 1, out = 0;
    for (uint32_t i = 0; i != values.size(); ++i) {
      if (!is_moved[i])
        initOperand(op, in++, values[i]);
      else if (phi == OpId::None)
        initOperand(op, 0, values[i]);
      else
        initOperand(phi, out++, values[i]);
    }
    if (phi != OpId::None)
      initOperand(op, 0, phi);
    op_pool[op].operand_count = in;
  }
  appendBr(new_block, attachments[last(moved.back().block)].loc);
  return new_block;
}

BlockId Func::splitBlock(OpId op) {
  BlockId b = op_pool[op].block, new_block = addBlock();
  if (OpId before = op_pool[op].prev; before == OpId::None) {
    if (recordsAt(b) != ~0u)
      appendRecords(std::exchange(records_at_start[b], {}), OpId::None, new_block);
  } else if (recordsAfter(before) != ~0u) {
    appendRecords(std::exchange(records_after_op[before], {}), OpId::None, new_block);
  }
  Block &bb = blocks[b], &rest = blocks[new_block];
  rest = {op, bb.last, 0, 0, bb.succs, bb.num_succs};
  bb.last = op_pool[op].prev;
  (bb.last == OpId::None ? bb.first : op_pool[bb.last].next) = OpId::None;
  op_pool[op].prev = OpId::None;
  bb.num_succs = 0;
  for (; op != OpId::None; op = op_pool[op].next)
    op_pool[op].block = new_block;
  for (uint32_t i = 0; i != numSuccs(new_block); ++i)
    setPred(succs(new_block)[i], predIndex(new_block, i), {new_block, i});
  return new_block;
}

void Func::mergeSuccessor(BlockId b) {
  BlockId s = succs(b)[0];
  // Facts about a loop that the merged block now branches back in.
  if (uint32_t meta = attachments[last(b)].meta;
      meta && op_pool[last(s)].opc == Opcode::CondBr && !attachments[last(s)].meta)
    attachments[last(s)].meta = meta;
  erase(last(b));
  if (recordsAt(s) != ~0u)
    appendRecords(std::exchange(records_at_start[s], {}), last(b), b);
  Block &bb = blocks[b], &succ = blocks[s];
  for (OpId op = succ.first; op != OpId::None; op = op_pool[op].next)
    op_pool[op].block = b;
  op_pool[succ.first].prev = bb.last;
  (bb.last == OpId::None ? bb.first : op_pool[bb.last].next) = succ.first;
  bb.last = succ.last;
  bb.succs = succ.succs;
  bb.num_succs = succ.num_succs;
  for (uint32_t i = 0; i != numSuccs(b); ++i)
    setPred(succs(b)[i], predIndex(b, i), {b, i});
  succ = Block();
  ++num_erased_blocks;
}

void Func::eraseBlock(BlockId b) {
  if (hasRecords()) [[unlikely]] {
    if (recordsAt(b) != ~0u)
      eraseRecords(records_at_start[b]);
    for (OpId op : ops(b))
      if (recordsAfter(op) != ~0u)
        eraseRecords(records_after_op[op]);
  }
  while (blocks[b].last != OpId::None)
    remove(blocks[b].last);
  blocks[b] = Block();
  ++num_erased_blocks;
}

uint32_t Func::addWords(std::span<const uint32_t> w) { return word_pool.append(*arena, w).begin; }

// The slot of `c`, or the free slot where it belongs. The first 16 bytes of
// an op identify a constant.
OpId *Func::findConst(const Op &c) {
  uint64_t key[2];
  memcpy(key, &c, 16);
  uint64_t h = (key[0] ^ (key[1] + 0x9e3779b97f4a7c15)) * 0xbf58476d1ce4e5b9;
  uint32_t mask = const_table.size() - 1;
  for (uint32_t s = h >> 32;; ++s) {
    OpId &slot = const_table[s & mask];
    if (slot == OpId::None || !memcmp(&op_pool[slot], &c, 16))
      return &slot;
  }
}

OpId Func::getConst(Opcode opc, TypeId type, uint64_t bits, unsigned flags) {
  assert(isConstant(opc));
  if (4 * (num_consts + 1) > 3 * const_table.size()) {
    const_table.assign(*arena, const_table.empty() ? 32 : const_table.size() * 2, OpId::None);
    for (uint32_t i = 0; i != op_pool.size(); ++i)
      if (isConstant(op_pool[OpId(i)].opc))
        *findConst(op_pool[OpId(i)]) = OpId(i);
  }
  Op c;
  c.opc = opc;
  c.type = type;
  c.flags = flags;
  c.operands = uint32_t(bits);
  c.extra = uint32_t(bits >> 32);
  OpId *slot = findConst(c);
  if (*slot == OpId::None) {
    *slot = op_pool.push(*arena, c);
    attachments.push(*arena, {});
    ++num_consts;
  }
  return *slot;
}

TypeId ModuleInfo::getIntType(uint32_t bits) {
  return types.findOrPush(0, {TypeKind::Int, bits, std::bit_ceil((bits + 7) / 8)},
                          [=](const TypeInfo &t) { return t.kind == TypeKind::Int && t.bits == bits; });
}

TypeId ModuleInfo::getPtrType() const {
  uint32_t i = 0;
  while (types[TypeId(i)].kind != TypeKind::Ptr)
    ++i;
  return TypeId(i);
}

TypeId ModuleInfo::getVectorType(TypeId element, uint32_t count) {
  const TypeInfo &e = types[element];
  TypeInfo t{TypeKind::Vector, e.bits * count, e.size * count, 0, 0, element};
  if (e.bits == 1)
    t.kind = TypeKind::Other, t.size = std::max(1u, count / 8);
  return types.findOrPush(
      0, t, [&](const TypeInfo &x) { return x.kind == t.kind && x.bits == t.bits && x.element == t.element; });
}

TypeId ModuleInfo::getBytesType(uint64_t size) {
  return types.findOrPush(0, {TypeKind::Bytes, 0, size},
                          [=](const TypeInfo &t) { return t.kind == TypeKind::Bytes && t.size == size; });
}

uint32_t ModuleInfo::getMemIntrinsic(Intrinsic kind, unsigned dst_align, unsigned src_align) {
  CallInfo info;
  info.kind = kind;
  info.reads = kind != Intrinsic::Memset;
  info.arg_mem_only = info.created = true;
  info.may_not_return = info.may_unwind = info.may_free = false;
  info.is_intrinsic = true;
  info.no_capture = 3;
  info.dst_align = dst_align;
  info.src_align = src_align;
  uint32_t first = calls.size();
  while (first && calls[first - 1].created)
    --first;
  return calls.findOrPush(first, info, [&](const CallInfo &c) { return c == info; });
}

uint32_t ModuleInfo::getConstantData(std::span<const uint8_t> data, unsigned log_align) {
  std::lock_guard lock(constant_data_mutex);
  for (uint32_t i = symbols.size(); i-- && symbols[i].created;)
    if (symbols[i].data && symbols[i].size == data.size() && symbols[i].align == log_align &&
        !memcmp(symbols[i].data, data.data(), data.size()))
      return i;
  getBytesType(data.size());
  uint8_t *copy = constant_data.emplace_back(new uint8_t[data.size()]).get();
  memcpy(copy, data.data(), data.size());
  SymbolInfo s{};
  s.is_object = s.is_non_null = s.is_constant = s.created = true;
  s.align = log_align;
  s.size = data.size();
  s.data = copy;
  return symbols.push(s);
}

uint32_t ModuleInfo::getRelativeTable(std::span<const RelativeAddress> entries) {
  std::lock_guard lock(constant_data_mutex);
  for (uint32_t i = symbols.size(); i-- && symbols[i].created;) {
    const SymbolInfo &s = symbols[i];
    uint32_t j = 0;
    while (s.num_addresses == entries.size() && j != entries.size() &&
           relative_addresses[s.first_address + j] == entries[j])
      ++j;
    if (j == entries.size())
      return i;
  }
  SymbolInfo s{};
  s.is_object = s.is_non_null = s.is_constant = s.created = true;
  s.align = 2;
  s.size = 4 * entries.size();
  s.first_address = relative_addresses.size();
  s.num_addresses = entries.size();
  for (const RelativeAddress &a : entries)
    relative_addresses.push(a);
  return symbols.push(s);
}

uint32_t calleeOf(const Func &f, const ModuleInfo &m, OpId call) {
  const Op &callee = f[f.operands(call).back()];
  if (callee.opc != Opcode::ConstSymbol)
    return ~0u;
  uint32_t function = m.symbols[callee.extra].function;
  return function != ~0u && m.functions[function].signature == m.calls[f[call].extra].signature ? function : ~0u;
}

void expandMinMax(Func &f, ModuleInfo &m, bool only_vectors) {
  for (uint32_t i = 0, n = f.numOps(); i != n; ++i) {
    const OpId op{i};
    if (!isMinMax(f[op].opc))
      continue;
    const TypeInfo t = m.types[f[op].type];
    if (only_vectors && t.kind != TypeKind::Vector)
      continue;
    TypeId bool_type = m.getIntType(1);
    if (t.kind == TypeKind::Vector)
      bool_type = m.getVectorType(bool_type, t.bits / m.types[t.element].bits);
    const OpId x = f.operand(op, 0), y = f.operand(op, 1);
    // umax (x, 1) => x == 0 ? 1 : x, as the op that computes x may also compare it with 0.
    const bool is_zero_test = f[op].opc == Opcode::UMax && f[y].opc == Opcode::ConstInt && f.constBits(y) == 1;
    const OpId bound = is_zero_test ? f.getConst(Opcode::ConstInt, f[op].type, 0) : y;
    const Pred p = is_zero_test ? Pred::NE : predOf(f[op].opc);
    const OpId cond = f.insert(op, Opcode::ICmp, bool_type, predFlags(p), {x, bound});
    f.change(op, Opcode::Select, 0, {{cond, x, y}}, 0);
  }
}

bool isRemovable(const ModuleInfo &m, const Op &def) {
  switch (def.opc) {
  case Opcode::Load:
    return !(def.flags & Volatile);
  case Opcode::Call:
    return m.calls[def.extra].isRemovable();
  case Opcode::Store:
  case Opcode::LandingPad:
    return false;
  default:
    return !isTerminator(def.opc);
  }
}

bool isSpeculatable(const Func &f, const ModuleInfo &m, OpId op) {
  const Op &def = f[op];
  if (def.opc == Opcode::Call)
    return m.calls[def.extra].speculatable;
  if (def.opc >= Opcode::UDiv && def.opc <= Opcode::SRem) {
    // The most negative value divided by -1 traps.
    OpId by = f.operand(op, 1);
    return (def.opc == Opcode::UDiv || def.opc == Opcode::URem) && f[by].opc == Opcode::ConstInt && f.constBits(by);
  }
  return isArithmetic(def.opc);
}

uint32_t takenSucc(const Func &f, OpId t, OpId cond) {
  if (f[t].opc == Opcode::CondBr)
    return !f.constBits(cond);
  uint32_t n = f[t].numOperands();
  while (--n && f.operand(t, n) != cond)
    ;
  return n;
}

void eraseWithOperands(Func &f, const ModuleInfo &m, OpId op) {
  Vec<OpId> worklist;
  worklist.push(f.temp(), op);
  while (!worklist.empty()) {
    OpId dead = worklist.pop();
    if (f[dead].opc == Opcode::Dead)
      continue; // It was an operand twice.
    OperandRange operands = f.operands(dead);
    f.erase(dead);
    for (OpId v : operands)
      if (!f.hasUses(v) && f[v].block != BlockId::None && isRemovable(m, f[v]))
        worklist.push(f.temp(), v);
  }
}

void removeUnreachable(Func &f, const Vec<BlockId> &rpo) {
  if (rpo.size() == f.numLiveBlocks())
    return;
  Vec<bool, BlockId> reached(f.temp(), f.numBlocks(), false);
  for (BlockId b : rpo)
    reached[b] = true;
  for (BlockId b : rpo)
    for (uint32_t i = f.numPreds(b); i--;)
      if (!reached[f.preds(b)[i]])
        f.removePred(b, i);
  for (uint32_t b = 0; b != f.numBlocks(); ++b)
    if (!reached[BlockId(b)] && f.first(BlockId(b)) != OpId::None)
      f.eraseBlock(BlockId(b));
}

OpId firstNonPhi(const Func &f, BlockId b) {
  OpId op = f.first(b);
  while (f[op].opc == Opcode::Phi)
    op = f.next(op);
  return op;
}

void computeRPO(const Func &f, Temp &temp, Vec<BlockId> &rpo) {
  Vec<bool, BlockId> seen(temp, f.numBlocks(), false);
  Vec<WalkFrame> stack;
  stack.extend(temp, f.numBlocks());
  rpo.clear();
  auto enter = [&](BlockId b, BlockId) { return !std::exchange(seen[b], true); };
  walkDepthFirst(f, stack.begin(), enter, [&](BlockId b) { rpo.push(temp, b); });
  std::ranges::reverse(rpo);
}
} // namespace miniopt
