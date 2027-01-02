//===- SwitchToLookup.cpp - Switches that select constants ----------------===//
#include "Passes/Passes.h"
#include "Passes/Simplify.h"
#include <algorithm>
#include <bit>

namespace miniopt {
static bool isBranch(const Func &f, BlockId b) {
  const OpId op = f.first(b);
  return f[op].opc == Opcode::Br && !f.attachments[op].meta;
}

// Returns the operand number of the constant if `cond` is x == constant or x != constant.
static bool isTest(const Func &f, OpId cond, OpId x) {
  return f[cond].opc == Opcode::ICmp && isEquality(getPred(f[cond])) && f[f.operand(cond, 1)].opc == Opcode::ConstInt &&
         (x == OpId::None || f.operand(cond, 0) == x);
}

// Returns the entry of `dest` to which the edge leads, directly or over an empty block, or none.
uint32_t SwitchToLookup::findWay(const Func &f, Edge e) const {
  const BlockId s = f.succs(e.block)[e.index];
  return s == dest ? f.predIndex(e.block, e.index) : isBranch(f, s) && f.succs(s)[0] == dest ? f.predIndex(s, 0) : none;
}

// Adds a case unless an earlier one has the same constant. Returns false if `e` does not lead to `dest`.
bool SwitchToLookup::addCase(const Func &f, OpId constant, Edge e) {
  if (dest == BlockId::None) {
    dest = f.succs(e.block)[e.index];
    if (isBranch(f, dest))
      dest = f.succs(dest)[0];
    if (dest == e.block || f[f.first(dest)].opc != Opcode::Phi)
      return false;
  }
  const uint32_t way = findWay(f, e);
  const uint64_t c = f.constBits(constant);
  if (way != none && std::ranges::find(cases, c, &Case::constant) == cases.end())
    cases.push(temp, {c, way});
  return way != none;
}

// Finds the cases of a switch, or of a chain of blocks that compare `x` with constants. `other` is the edge for the
// other values of `x`.
bool SwitchToLookup::findCases(const Func &f, BlockId b) {
  const OpId t = f.last(b);
  chain.clear();
  cases.clear();
  dest = BlockId::None;
  if (f[t].opc == Opcode::Switch) {
    x = f.operand(t, 0);
    other = {b, 0};
    chain.push(temp, b);
    for (uint32_t i = 1; i != f.numSuccs(b); ++i)
      if (!addCase(f, f.operand(t, i), {b, i}))
        return false;
    return true;
  }
  x = OpId::None;
  auto find_test = [&](BlockId c) {
    const OpId t = f.last(c);
    return f[t].opc == Opcode::CondBr && !f[t].extra && !f.attachments[t].meta && isTest(f, f.operand(t, 0), x);
  };
  auto has_only_test = [&](BlockId c) {
    const OpId t = f.last(c), cond = f.operand(t, 0);
    return f.numPreds(c) == 1 && f.first(c) == cond && f.next(cond) == t && f.hasOneUse(cond);
  };
  auto edge_of = [&](BlockId c, bool is_equal) {
    return Edge{c, (getPred(f[f.operand(f.last(c), 0)]) == Pred::EQ) != is_equal};
  };
  for (BlockId c = b; find_test(c) && !contains(chain, c) && (c == b || has_only_test(c));
       c = f.succs(c)[other.index]) {
    const OpId cond = f.operand(f.last(c), 0);
    if (!addCase(f, f.operand(cond, 1), edge_of(c, true)))
      break;
    x = f.operand(cond, 0);
    other = edge_of(c, false);
    chain.push(temp, c);
  }
  if (chain.empty())
    return false;
  // The chain may begin before `b`.
  return !(has_only_test(b) && find_test(f.preds(b)[0]) && findWay(f, edge_of(f.preds(b)[0], true)) != none);
}

// Finds the entry of `dest` for `other`, also over a block that only computes values for the phis, or returns none.
// Selects there can have more cases.
uint32_t SwitchToLookup::findDefault(const Func &f) {
  uint32_t way = findWay(f, other);
  if (way == none) {
    const BlockId s = f.succs(other.block)[other.index];
    const OpId t = f.last(s);
    if (f.numPreds(s) != 1 || f[t].opc != Opcode::Br || f.attachments[t].meta || f.succs(s)[0] != dest)
      return none;
    way = f.predIndex(s, 0);
    for (OpId op : f.ops(s)) {
      if (op == t)
        break;
      if (!isRemovable(m, f[op]))
        return none;
      for (UseRef u : f.uses(op))
        if (f[u.user].opc == Opcode::Phi ? f[u.user].block != dest || u.n != way : f[u.user].block != s)
          return none;
    }
  }
  for (OpId phi : f.phis(dest))
    for (OpId v = f.operand(phi, way); f[v].opc == Opcode::Select && isTest(f, f.operand(v, 0), x);) {
      const OpId cond = f.operand(v, 0);
      const uint64_t c = f.constBits(f.operand(cond, 1));
      if (std::ranges::find(cases, c, &Case::constant) == cases.end())
        cases.push(temp, {c, way});
      v = f.operand(v, getPred(f[cond]) == Pred::EQ ? 2 : 1);
    }
  return way;
}

// Returns the value of `phi` for a case, or for the other values if `c` is null.
OpId SwitchToLookup::valueOf(const Func &f, OpId phi, const Case *c) const {
  OpId v = f.operand(phi, c ? c->way : default_way);
  while (f[v].opc == Opcode::Select && isTest(f, f.operand(v, 0), x)) {
    const OpId cond = f.operand(v, 0);
    const bool is_equal = c && c->constant == f.constBits(f.operand(cond, 1));
    v = f.operand(v, (getPred(f[cond]) == Pred::EQ) == is_equal ? 1 : 2);
  }
  return v;
}

// Adds a table of addresses for `phi`. Returns false if not all values are null or near.
bool SwitchToLookup::findAddresses(const Func &f, OpId phi, uint32_t size) {
  if (!m.has_relative_tables || m.types[f[phi].type].bits != 64)
    return false;
  Lookup x{phi, Addresses, OpId::None, 0, 0, 32, 0, false, false};
  using Address = ModuleInfo::RelativeAddress;
  Vec<Address> entries;
  auto read = [&](const Case *c, Address &a) {
    const OpId v = valueOf(f, phi, c);
    if (f[v].opc == Opcode::ConstNull) {
      a = {none, 0};
      return true;
    }
    // Alias analysis takes the result for a pointer that cannot point to an uncaptured variable.
    if (f[v].opc != Opcode::ConstSymbol || !m.symbols[f[v].extra].is_near || m.symbols[f[v].extra].is_uncaptured)
      return false;
    a = {f[v].extra, int32_t(f.symbolOffset(v))};
    return true;
  };
  // No value of `x` has an index without a case if there is no default.
  Address other_value;
  if (!read(default_way != none ? nullptr : &cases[0], other_value))
    return false;
  entries.assign(temp, size, other_value);
  for (uint32_t i = 0; i != cases.size(); ++i)
    if (!read(&cases[i], entries[indices[i]]))
      return false;
  for (const Address &a : entries)
    x.has_null |= a.symbol == none;
  // The end of an object, also of one without a size, may be the address of the table. The entry would be 0 then.
  auto is_nonzero = [&](const Address &a) {
    const SymbolInfo &s = m.symbols[a.symbol];
    return uint32_t(a.offset) < s.size || (!a.offset && s.function != none);
  };
  for (const Address &a : entries)
    if (x.has_null && a.symbol != none && !is_nonzero(a))
      return false;
  x.symbol = m.getRelativeTable(entries);
  lookups.push(temp, x);
  return true;
}

// Adds the cheapest lookup for `phi`. Returns false if its values are not constants.
bool SwitchToLookup::findLookup(const Func &f, OpId phi, uint32_t size) {
  const TypeInfo &t = m.types[f[phi].type];
  Lookup x{phi, Same, valueOf(f, phi, &cases[0]), 0, 0, 0, 0, false, false};
  const bool has_default = default_way != none;
  const OpId default_value = has_default ? valueOf(f, phi, nullptr) : x.value;
  if (default_value == x.value &&
      std::ranges::all_of(cases, [&](const Case &c) { return valueOf(f, phi, &c) == x.value; })) {
    lookups.push(temp, x);
    return true;
  }
  if (t.kind == TypeKind::Ptr)
    return findAddresses(f, phi, size);
  const bool is_int = t.kind == TypeKind::Int;
  if (!is_int && t.kind != TypeKind::Float)
    return false;
  const Opcode opc = is_int ? Opcode::ConstInt : Opcode::ConstFP;
  values.assign(temp, size, 0);
  is_known.assign(temp, size, has_default);
  if (has_default) {
    if (f[default_value].opc != opc)
      return false;
    values.assign(temp, size, f.constBits(default_value));
  }
  for (uint32_t i = 0; i != cases.size(); ++i) {
    const OpId v = valueOf(f, phi, &cases[i]);
    if (f[v].opc != opc)
      return false;
    values[indices[i]] = f.constBits(v);
    is_known[indices[i]] = true;
  }

  const uint64_t mask = lowBits(t.bits);
  // Returns the number of bits for the values minus `base`.
  auto width_from = [&](uint64_t base) {
    uint64_t all = 1;
    for (uint32_t i = 0; i != size; ++i)
      if (is_known[i])
        all |= (values[i] - base) & mask;
    return unsigned(std::bit_width(all));
  };
  if (is_int) {
    // Index 0 is that of a case.
    x.base = values[0];
    if (size > 1 && is_known[1]) {
      x.factor = (values[1] - values[0]) & mask;
      bool is_linear = true;
      for (uint32_t i = 2; i != size; ++i)
        is_linear &= !is_known[i] || values[i] == ((x.base + i * x.factor) & mask);
      if (is_linear) {
        x.form = Linear;
        lookups.push(temp, x);
        return true;
      }
    }
    int64_t min = INT64_MAX;
    for (uint32_t i = 0; i != size; ++i)
      if (is_known[i])
        min = std::min(min, signExtend(values[i], t.bits));
    for (uint64_t base : {uint64_t(0), uint64_t(min)})
      if (const unsigned width = width_from(base); uint64_t(width) * size <= 64) {
        x.form = Bits, x.base = base & mask, x.factor = 0, x.width = width;
        for (uint32_t i = 0; i != size; ++i)
          if (is_known[i])
            x.factor |= ((values[i] - base) & mask) << i * width;
        lookups.push(temp, x);
        return true;
      }
  }

  // The elements have a power of two of bytes.
  if (!std::has_single_bit(m.types[f[phi].type].size) || t.bits > 64)
    return false;
  x.form = Array;
  x.width = 8 * t.size;
  if (is_int) {
    bool is_signed = true, is_unsigned = true;
    for (x.width = 8; x.width < 8 * t.size; x.width *= 2) {
      is_signed = is_unsigned = true;
      for (uint32_t i = 0; i != size; ++i) {
        is_unsigned &= values[i] <= lowBits(x.width);
        is_signed &= (signExtend(values[i], x.width) & mask) == values[i];
      }
      if (is_signed || is_unsigned)
        break;
    }
    x.is_signed = !is_unsigned;
  }
  Vec<uint8_t> data;
  for (uint64_t v : values)
    for (unsigned i = 0; i != x.width; i += 8)
      data.push(temp, v >> i);
  x.symbol = m.getConstantData(data, std::countr_zero(x.width / 8));
  lookups.push(temp, x);
  return true;
}

// Returns the value of `x` for `index`, an i64.
OpId SwitchToLookup::emit(Func &f, OpId before, const Lookup &x, OpId index) {
  const TypeId type = f[x.phi].type, int64_type = f[index].type;
  auto add = [&](Opcode opc, TypeId t, std::initializer_list<OpId> operands, unsigned flags = 0, uint32_t extra = 0) {
    const OpId op = f.insert(before, opc, t, flags, operands, extra), known = simplify(f, m, op);
    if (known == OpId::None)
      return op;
    f.erase(op);
    return known;
  };
  auto cast = [&](OpId v, TypeId to, bool is_signed) {
    const uint32_t from_bits = m.types[f[v].type].bits, to_bits = m.types[to].bits;
    return from_bits == to_bits  ? v
           : from_bits > to_bits ? add(Opcode::Trunc, to, {v})
                                 : add(is_signed ? Opcode::SExt : Opcode::ZExt, to, {v});
  };
  switch (x.form) {
  case Same:
    return x.value;
  case Linear:
    return add(
        Opcode::Add, type,
        {add(Opcode::Mul, type, {cast(index, type, false), getInt(f, type, x.factor)}), getInt(f, type, x.base)});
  case Bits: {
    const bool is_power = std::has_single_bit(x.width);
    const OpId shift = add(is_power ? Opcode::Shl : Opcode::Mul, int64_type,
                           {index, getInt(f, int64_type, is_power ? std::countr_zero(x.width) : x.width)});
    OpId v = add(Opcode::LShr, int64_type, {getInt(f, int64_type, x.factor), shift});
    if (x.width < m.types[type].bits)
      v = add(Opcode::And, int64_type, {v, getInt(f, int64_type, lowBits(x.width))});
    v = cast(v, type, false);
    return add(Opcode::Add, type, {v, getInt(f, type, x.base)});
  }
  case Array: {
    const TypeId ptr = m.getPtrType(), element = m.types[type].kind == TypeKind::Int ? m.getIntType(x.width) : type;
    const OpId array = f.getConst(Opcode::ConstSymbol, ptr, uint64_t(x.symbol) << 32);
    const OpId address = add(Opcode::GEP, ptr, {array, index}, InBounds | NSW | NUW, x.width / 8);
    return cast(add(Opcode::Load, element, {address}, std::countr_zero(x.width / 8)), type, x.is_signed);
  }
  case Addresses: {
    const TypeId int32_type = m.getIntType(32);
    const OpId table = f.getConst(Opcode::ConstSymbol, type, uint64_t(x.symbol) << 32);
    const OpId entry = add(Opcode::GEP, type, {table, index}, InBounds | NSW | NUW, 4);
    const OpId distance = add(Opcode::Load, int32_type, {entry}, 2);
    // A GEP would stand for an address in the table.
    const OpId base = add(Opcode::PtrToInt, int64_type, {table});
    const OpId address = add(Opcode::Add, int64_type, {base, add(Opcode::SExt, int64_type, {distance})});
    const OpId v = add(Opcode::IntToPtr, type, {address});
    if (!x.has_null)
      return v;
    const OpId is_null = add(Opcode::ICmp, m.getIntType(1), {distance, getInt(f, int32_type, 0)}, predFlags(Pred::EQ));
    return add(Opcode::Select, type, {is_null, f.getConst(Opcode::ConstNull, type, 0), v});
  }
  }
  __builtin_unreachable();
}

// Fills lookups for `last` + 1 indices, those in `offsets` shifted right by `shift`.
bool SwitchToLookup::findLookups(const Func &f, uint64_t last, unsigned shift, bool is_unreachable) {
  const uint32_t size = last + 1;
  // Other numbers than those of the cases lead elsewhere.
  if (last >= max_size || (size != cases.size() && default_way == none && !is_unreachable))
    return false;
  indices.clear();
  for (uint64_t offset : offsets)
    indices.push(temp, offset >> shift);
  const uint32_t min_density = m.functions[f.index].optimizes_size ? 40 : 10;
  const bool is_dense = uint64_t(cases.size()) * 100 >= uint64_t(size) * min_density;
  lookups.clear();
  for (OpId phi : f.phis(dest))
    if (!findLookup(f, phi, size) || (lookups.back().form >= Array && !is_dense))
      return false;
  return true;
}

// Replaces the branches of `chain`. Uses default_way for the values of x that are between the cases.
bool SwitchToLookup::replace(Func &f) {
  const BlockId b = chain[0], other_block = f.succs(other.block)[other.index];
  const OpId t = f.last(b);
  const TypeId type = f[x].type;
  const unsigned bits = m.types[type].bits;
  const bool has_default = default_way != none, is_unreachable = f[f.first(other_block)].opc == Opcode::Unreachable;
  if (cases.size() < min_cases)
    return false;

  // index = (x - base) >> shift. The numbers are in a circle: start behind the larger of two gaps.
  uint64_t min[2] = {~0ull, ~0ull}, max[2] = {};
  const uint64_t sign = 1ull << (bits - 1), mask = lowBits(bits);
  for (const Case &k : cases)
    for (uint64_t is_signed : {0, 1}) {
      const uint64_t c = k.constant ^ (is_signed ? sign : 0);
      min[is_signed] = std::min(min[is_signed], c);
      max[is_signed] = std::max(max[is_signed], c);
    }
  const bool is_signed = max[1] - min[1] < max[0] - min[0];
  const uint64_t base = min[is_signed] ^ (is_signed ? sign : 0);
  uint64_t range = max[is_signed] - min[is_signed];
  // With an entry for all numbers that x can be, no comparison is needed.
  if (const uint64_t possible = possibleBits(f, m, x);
      has_default && !base && possible > range && possible / 2 <= range)
    range = possible;
  offsets.clear();
  uint64_t used_bits = 0;
  for (const Case &k : cases) {
    offsets.push(temp, (k.constant - base) & mask);
    used_bits |= offsets.back();
  }
  // Without a shift the values between the cases get the default from the array, and need no branch that is hard to
  // predict.
  const unsigned max_shift = std::countr_zero(used_bits);
  unsigned shift = is_unreachable ? max_shift : 0;
  uint64_t last;
  while (!findLookups(f, last = range >> shift, shift, is_unreachable)) {
    if (shift == max_shift)
      return false;
    shift = max_shift;
  }
  const uint32_t size = last + 1;

  const auto insert = [&](Opcode opc, OpId v, uint64_t c) {
    const OpId op = f.insert(t, opc, type, 0, {v, getInt(f, type, c)}), known = simplify(f, m, op);
    if (known == OpId::None)
      return op;
    f.erase(op);
    return known;
  };
  const bool has_all = is_unreachable || (!shift && (last == mask || (!base && possibleBits(f, m, x) < size)));
  OpId index = insert(Opcode::Add, x, -base);
  if (shift) {
    const OpId low = insert(Opcode::LShr, index, shift);
    // A rotation leads numbers between the cases behind the last index.
    index = has_all ? low : f.insert(t, Opcode::Or, type, 0, {low, insert(Opcode::Shl, index, bits - shift)});
  }

  // What the new code skips: blocks between the chain and `dest`.
  Vec<BlockId> skipped;
  for (BlockId c : chain)
    for (BlockId s : f.succs(c))
      if (s != dest && !contains(skipped, s) && !contains(chain, s) && (s != other_block || has_all || has_default))
        skipped.push(temp, s);
  for (const Vec<BlockId> *list : {&chain, &skipped})
    for (BlockId s : *list)
      if (s != b && f[f.last(s)].opc != Opcode::Unreachable)
        f.forgetRecords(s, dest, /*is_erased=*/false);

  const uint32_t loc = f.attachments[t].loc;
  const BlockId block = f.addBlock();
  const OpId br = f.appendBr(block, loc, dest);
  f.addPred(dest, {block, 0}, cases[0].way);
  const uint32_t entry = f.numPreds(dest) - 1;
  const TypeId int64_type = m.getIntType(64);
  const OpId wide = bits == 64 ? index : f.insert(br, Opcode::ZExt, int64_type, 0, {index});
  for (const Lookup &l : lookups) {
    if (has_default)
      f.setOperand(l.phi, default_way, valueOf(f, l.phi, nullptr));
    f.setOperand(l.phi, entry, emit(f, br, l, wide));
  }

  BlockId next = block;
  if (!has_all) {
    const OpId cond = f.insert(t, Opcode::ICmp, m.getIntType(1), predFlags(Pred::ULT), {index, getInt(f, type, size)});
    const OpId branch = f.create(Opcode::CondBr, f.void_type, 0, {&cond, 1});
    f.attachments[branch].loc = loc;
    next = f.addBlock();
    f.append(next, branch);
    f.setSuccs(next, {block, other_block});
    f.setPreds(block, {{next, 0}});
    f.addPred(other_block, {next, 1}, f.predIndex(other.block, other.index));
  }
  for (BlockId c : chain)
    f.keepSuccs(c, {});
  for (BlockId c : chain)
    if (c != b)
      f.eraseBlock(c);
  eraseWithOperands(f, m, t);
  f.appendBr(b, loc, next);
  f.setPreds(next, {{b, 0}});
  f.mergeSuccessor(b);
  for (BlockId s : skipped)
    if (!f.numPreds(s)) {
      f.keepSuccs(s, {});
      f.eraseBlock(s);
    }
  ++stats.lookups;
  return true;
}

bool SwitchToLookup::visit(Func &f, BlockId b) {
  if (!findCases(f, b) || m.types[f[x].type].kind != TypeKind::Int)
    return false;
  const uint32_t num_cases = cases.size();
  default_way = findDefault(f);
  if (default_way != none) {
    if (replace(f))
      return true;
    cases.shrink(num_cases);
    default_way = none;
  }
  return replace(f);
}

bool SwitchToLookup::run(Func &f) {
  if (m.functions[f.index].no_jump_tables)
    return false;
  bool changed = false;
  for (uint32_t b = 0, n = f.numBlocks(); b != n; ++b)
    if (f.first(BlockId(b)) != OpId::None)
      changed |= visit(f, BlockId(b));
  if (changed) {
    dt.of = nullptr;
    f.removeDead(m);
  }
  return changed;
}
} // namespace miniopt
