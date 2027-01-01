//===- ExpandStrcmp.cpp - Compare with short strings without a call -------===//
#include "Passes/Passes.h"
#include "Passes/Simplify.h"
#include <algorithm>

namespace miniopt {
// Returns whether all uses of `v` are comparisons with 0 by == or !=.
static bool onlyEqualityMatters(const Func &f, OpId v) {
  for (UseRef u : f.uses(v)) {
    if (f[u.user].opc != Opcode::ICmp || !isEquality(getPred(f[u.user])))
      return false;
    const OpId zero = f.operand(u.user, 1);
    if (f[zero].opc != Opcode::ConstInt || f.constBits(zero))
      return false;
  }
  return true;
}

// Returns how many bytes decide whether the other argument of `call` is equal to `string`, or 0 if `string` is not
// constant.
uint64_t ExpandStrcmp::numBytes(const Func &f, OpId call, OpId string) const {
  const std::optional<uint64_t> length = stringLength(f, m, string);
  if (!length)
    return 0;
  if (m.calls[f[call].extra].kind == Intrinsic::Strcmp)
    return *length + 1;
  const OpId limit = f.operand(call, 2);
  return f[limit].opc == Opcode::ConstInt ? std::min(*length + 1, f.constBits(limit)) : 0;
}

// strcmp(x, "a") == 0 => x[0] == 'a' && x[1] == 0
// Each byte has a block of its own: `x` may end before it.
void ExpandStrcmp::expand(Func &f, OpId call, OpId x, OpId string, uint64_t num_bytes) {
  const uint32_t loc = f.attachments[call].loc;
  const TypeId i8 = m.getIntType(8), i1 = m.getIntType(1);
  const OpId yes = f.getConst(Opcode::ConstInt, i1, 1);
  const std::span<const uint8_t> bytes = constantData(f, m, string);
  auto add = [&](BlockId to, Opcode opc, TypeId type, unsigned flags, std::initializer_list<OpId> operands,
                 uint32_t extra = 0) {
    const OpId op = f.create(opc, type, flags, {operands.begin(), operands.size()}, extra);
    f.attachments[op].loc = loc;
    f.append(to, op);
    return op;
  };
  BlockId b = f[call].block;
  const BlockId rest = f.splitBlock(call);
  const OpId is_different = f.insertPhi(call, i1, 0, num_bytes, loc);
  while (f.hasUses(call)) {
    const OpId test = f.firstUse(call).user;
    if (getPred(f[test]) == Pred::EQ) {
      const OpId operands[] = {is_different, yes};
      f.change(test, Opcode::Xor, 0, operands, 0);
    } else {
      f.replaceAllUses(test, is_different);
      f.erase(test);
    }
  }
  f.erase(call);
  Edge edges[max_bytes];
  for (uint32_t i = 0; i != num_bytes; ++i) {
    const OpId address =
        i ? add(b, Opcode::GEP, f[x].type, InBounds, {x, f.getConst(Opcode::ConstInt, m.getIntType(64), i)}, 1) : x;
    const OpId byte = add(b, Opcode::Load, i8, 0, {address});
    const OpId differs =
        add(b, Opcode::ICmp, i1, predFlags(Pred::NE), {byte, f.getConst(Opcode::ConstInt, i8, bytes[i])});
    edges[i] = {b, 0};
    if (i + 1 == num_bytes) {
      f.initOperand(is_different, i, differs);
      f.appendBr(b, loc, rest);
      break;
    }
    f.initOperand(is_different, i, yes);
    add(b, Opcode::CondBr, f.void_type, 0, {differs});
    const BlockId next = f.addBlock();
    f.setSuccs(b, {rest, next});
    f.setPreds(next, {{b, 1}});
    b = next;
  }
  f.setPreds(rest, {edges, num_bytes});
}

bool ExpandStrcmp::run(Func &f) {
  Vec<OpId> calls;
  for (uint32_t b = 0; b != f.numBlocks(); ++b)
    for (OpId op : f.ops(BlockId(b)))
      if (f[op].opc == Opcode::Call)
        if (const Intrinsic kind = m.calls[f[op].extra].kind; kind == Intrinsic::Strcmp || kind == Intrinsic::Strncmp)
          calls.push(temp, op);
  bool changed = false;
  for (OpId call : calls) {
    OpId x = f.operand(call, 0), string = f.operand(call, 1);
    uint64_t n = numBytes(f, call, string);
    if (!n)
      std::swap(x, string), n = numBytes(f, call, string);
    if (!n || n > max_bytes || !onlyEqualityMatters(f, call))
      continue;
    expand(f, call, x, string, n);
    changed = true;
  }
  if (changed)
    dt.of = nullptr;
  return changed;
}
} // namespace miniopt
