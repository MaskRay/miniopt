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

// Adds the entry of `dest` to which successor `succ` of `b` leads to `ways`. Returns false if it leads elsewhere.
bool SwitchToLookup::findWay(const Func &f, BlockId b, uint32_t succ) {
  const BlockId s = f.succs(b)[succ];
  if (s == dest)
    ways.push(temp, f.predIndex(b, succ));
  else if (isBranch(f, s) && f.succs(s)[0] == dest)
    ways.push(temp, f.predIndex(s, 0));
  else
    return false;
  return true;
}

// Adds the cheapest lookup for `phi`. Returns false if its values are not constants.
bool SwitchToLookup::findLookup(const Func &f, OpId phi, uint32_t size, bool has_default) {
  const TypeInfo &t = m.types[f[phi].type];
  Lookup x{phi, Same, f.operand(phi, ways[1]), 0, 0, 0, 0, false};
  if (std::ranges::all_of(ways.slice(!has_default, ways.size() - !has_default),
                          [&](uint32_t i) { return f.operand(phi, i) == x.value; })) {
    lookups.push(temp, x);
    return true;
  }
  const bool is_int = t.kind == TypeKind::Int;
  if (!is_int && t.kind != TypeKind::Float)
    return false;
  const Opcode opc = is_int ? Opcode::ConstInt : Opcode::ConstFP;
  values.assign(temp, size, 0);
  is_known.assign(temp, size, has_default);
  if (has_default) {
    const OpId v = f.operand(phi, ways[0]);
    if (f[v].opc != opc)
      return false;
    values.assign(temp, size, f.constBits(v));
  }
  for (uint32_t i = 1; i != ways.size(); ++i) {
    const OpId v = f.operand(phi, ways[i]);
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
  }
  __builtin_unreachable();
}

// Fills lookups for `last` + 1 indices, those in `offsets` shifted right by `shift`.
bool SwitchToLookup::findLookups(const Func &f, uint64_t last, unsigned shift, bool has_default, bool is_unreachable) {
  const uint32_t num_cases = ways.size() - 1, size = last + 1;
  // Other numbers than those of the cases lead elsewhere.
  if (last >= max_size || (size != num_cases && !has_default && !is_unreachable))
    return false;
  indices.clear();
  for (uint64_t x : offsets)
    indices.push(temp, x >> shift);
  const uint32_t min_density = m.functions[f.index].optimizes_size ? 40 : 10;
  const bool is_dense = uint64_t(num_cases) * 100 >= uint64_t(size) * min_density;
  lookups.clear();
  for (OpId phi : f.phis(dest))
    if (!findLookup(f, phi, size, has_default) || (lookups.back().form == Array && !is_dense))
      return false;
  return true;
}

bool SwitchToLookup::visit(Func &f, BlockId b) {
  const OpId t = f.last(b);
  const uint32_t num_cases = f.numSuccs(b) - 1;
  if (f[t].opc != Opcode::Switch || num_cases < min_cases)
    return false;
  const OpId x = f.operand(t, 0);
  const TypeId type = f[x].type;
  const unsigned bits = m.types[type].bits;
  if (m.types[type].kind != TypeKind::Int)
    return false;

  dest = f.succs(b)[1];
  if (isBranch(f, dest))
    dest = f.succs(dest)[0];
  if (dest == b || f[f.first(dest)].opc != Opcode::Phi)
    return false;
  ways.clear();
  const BlockId other = f.succs(b)[0];
  const bool has_default = findWay(f, b, 0), is_unreachable = f[f.first(other)].opc == Opcode::Unreachable;
  if (!has_default)
    ways.push(temp, 0);
  for (uint32_t i = 1; i <= num_cases; ++i)
    if (!findWay(f, b, i))
      return false;

  // index = (x - base) >> shift. The numbers are in a circle: start behind the larger of two gaps.
  uint64_t min[2] = {~0ull, ~0ull}, max[2] = {};
  const uint64_t sign = 1ull << (bits - 1), mask = lowBits(bits);
  for (uint32_t i = 1; i <= num_cases; ++i)
    for (uint64_t is_signed : {0, 1}) {
      const uint64_t c = f.constBits(f.operand(t, i)) ^ (is_signed ? sign : 0);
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
  offsets.assign(temp, 1, 0);
  uint64_t used_bits = 0;
  for (uint32_t i = 1; i <= num_cases; ++i) {
    offsets.push(temp, (f.constBits(f.operand(t, i)) - base) & mask);
    used_bits |= offsets.back();
  }
  // Without a shift the values between the cases get the default from the array, and need no branch that is hard to
  // predict.
  const unsigned max_shift = std::countr_zero(used_bits);
  unsigned shift = is_unreachable ? max_shift : 0;
  uint64_t last;
  while (!findLookups(f, last = range >> shift, shift, has_default, is_unreachable)) {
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

  Vec<BlockId> skipped;
  for (BlockId s : f.succs(b))
    if (s != dest && !contains(skipped, s) && (s != other || has_all || has_default))
      skipped.push(temp, s);
  for (BlockId s : skipped)
    if (isBranch(f, s))
      f.forgetRecords(s, dest, /*is_erased=*/false);

  const BlockId block = f.addBlock();
  const uint32_t loc = f.attachments[t].loc;
  const OpId br = f.appendBr(block, loc, dest);
  f.addPred(dest, {block, 0}, ways[1]);
  const uint32_t entry = f.numPreds(dest) - 1;
  const TypeId int64_type = m.getIntType(64);
  const OpId wide = bits == 64 ? index : f.insert(br, Opcode::ZExt, int64_type, 0, {index});
  for (const Lookup &l : lookups)
    f.setOperand(l.phi, entry, emit(f, br, l, wide));

  if (has_all) {
    f.keepSuccs(b, {});
    eraseWithOperands(f, m, t);
    f.appendBr(b, loc, block);
    f.setPreds(block, {{b, 0}});
    f.mergeSuccessor(b);
  } else {
    const OpId cond = f.insert(t, Opcode::ICmp, m.getIntType(1), predFlags(Pred::ULT), {index, getInt(f, type, size)});
    const uint32_t kept = 0;
    f.keepSuccs(b, {&kept, 1});
    const uint32_t i = f.predIndex(b, 0);
    eraseWithOperands(f, m, t);
    const OpId branch = f.create(Opcode::CondBr, f.void_type, 0, {&cond, 1});
    f.attachments[branch].loc = loc;
    f.append(b, branch);
    f.setSuccs(b, {block, other});
    f.setPreds(block, {{b, 0}});
    f.setPred(other, i, {b, 1});
  }
  for (BlockId s : skipped)
    if (!f.numPreds(s)) {
      f.keepSuccs(s, {});
      f.eraseBlock(s);
    }
  ++stats.lookups;
  return true;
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
