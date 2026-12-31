//===- TailRecursion.cpp - Turn tail recursion into a loop ----------------===//
#include "Passes/Passes.h"
#include <algorithm>

namespace miniopt {
// Whether another call can reuse the frame: no slot outlives an iteration.
bool TailRecursion::canReuseFrame(const Func &f) {
  for (uint32_t i = 0; i != f.num_args; ++i)
    if (f[OpId(i)].flags & ByVal)
      return false;
  aa.init(f);
  for (uint32_t b = 0; b != f.numBlocks(); ++b)
    for (OpId op : f.ops(BlockId(b))) {
      const Op &def = f[op];
      if (def.opc == Opcode::Alloca && (def.numOperands() || b || !aa.isUncaptured(op)))
        return false;
      // For example, setjmp.
      if (def.opc == Opcode::Call && m.calls[def.extra].is_pinned && !m.calls[def.extra].is_intrinsic)
        return false;
    }
  return true;
}

// Finds the last call of the function itself in `b` if nothing but operators
// and lifetime markers follow, and the result is combined at most with
// accumulator: ((call + x) + y).
bool TailRecursion::findCall(const Func &f, BlockId b) {
  OpId t = f.last(b), ret = t;
  if (f[t].opc == Opcode::Br)
    ret = firstNonPhi(f, f.succs(b)[0]);
  if (ret == OpId::None || f[ret].opc != Opcode::Ret)
    return false;
  OpId call = f.prev(t);
  for (; call != OpId::None; call = f.prev(call)) {
    if (f[call].opc == Opcode::Call && calleeOf(f, m, call) == f.index)
      break;
    if (!isSpeculatable(f, m, call) &&
        (f[call].opc != Opcode::Call || m.calls[f[call].extra].kind != Intrinsic::LifetimeEnd))
      return false;
  }
  if (call == OpId::None || m.calls[f[call].extra].no_tail)
    return false;
  for (uint32_t i = 0; i != f.num_args; ++i) {
    OpId v = f.operand(call, i);
    while (f[v].opc == Opcode::GEP)
      v = f.operand(v, 0);
    if (f[v].opc == Opcode::Alloca)
      return false;
  }
  if (!f[ret].numOperands()) {
    sites.push(temp, {call, OpId::None});
    return true;
  }

  OpId v = f.operand(ret, 0);
  if (ret != t)
    v = f.valueFrom(v, f[ret].block, f.predIndex(b, 0));
  OpId first = OpId::None, op = call;
  while (f.hasOneUse(op) && op != v) {
    op = f.firstUse(op).user;
    Opcode opc = f[op].opc;
    if (f[op].block != b || m.types[f[op].type].kind != TypeKind::Int || m.types[f[op].type].bits > 64 ||
        (opc != Opcode::Add && opc != Opcode::Mul && opc != Opcode::And && opc != Opcode::Or && opc != Opcode::Xor) ||
        (accumulator != Opcode::Dead && accumulator != opc))
      return false;
    if (first == OpId::None)
      first = op;
    if (f[first].opc != opc)
      return false;
  }
  if (op != v || !f.hasOneUse(op))
    return false;
  if (first != OpId::None)
    accumulator = f[first].opc;
  sites.push(temp, {call, first});
  return true;
}

bool TailRecursion::run(Func &f) {
  if (m.functions[f.index].no_tail_recursion)
    return false;
  sites.clear();
  accumulator = Opcode::Dead;
  bool can_reuse = false;
  for (uint32_t b = 0; b != f.numBlocks(); ++b)
    if (f.first(BlockId(b)) != OpId::None && findCall(f, BlockId(b)) && !can_reuse) {
      if (!canReuseFrame(f))
        return false;
      can_reuse = true;
    }
  if (sites.empty())
    return false;

  // The slots stay in the entry.
  BlockId entry = BlockId(0);
  OpId first = OpId::None;
  for (OpId op : f.ops(entry))
    if (f[op].opc != Opcode::Alloca) {
      if (first == OpId::None)
        first = op;
    } else if (first != OpId::None) {
      f.moveBefore(first, op);
    }
  BlockId header = f.splitBlock(first);
  f.appendBr(entry, 0, header);
  edges.assign(temp, sites.size() + 1, {BlockId::None, 0});
  edges[0] = {entry, 0};
  f.setPreds(header, edges);

  auto add_phi = [&](TypeId type) { return f.insertPhi(f.first(header), type, 0, edges.size()); };
  for (uint32_t i = 0; i != f.num_args; ++i) {
    OpId arg = OpId(i);
    if (std::ranges::all_of(sites, [&](const Site &s) { return f.operand(s.call, i) == arg; }))
      continue;
    OpId phi = add_phi(f[arg].type);
    f.replaceAllUses(arg, phi);
    f.initOperand(phi, 0, arg);
    for (uint32_t j = 0; j != sites.size(); ++j)
      f.initOperand(phi, j + 1, f.operand(sites[j].call, i));
  }
  OpId total = OpId::None;
  if (accumulator != Opcode::Dead) {
    TypeId type = f[sites[0].call].type;
    uint64_t identity = accumulator == Opcode::Mul ? 1 : accumulator == Opcode::And ? ~0ull : 0;
    total = add_phi(type);
    f.initOperand(total, 0, getInt(f, type, identity));
    for (uint32_t i = 0; i != sites.size(); ++i) {
      OpId value = total;
      if (OpId op = sites[i].first; op != OpId::None) {
        f.setOperand(op, f.operand(op, 0) != sites[i].call, total);
        // The sums are others than before.
        for (value = op;; value = f.firstUse(value).user) {
          f[value].flags = 0;
          f.attachments[value].meta = 0;
          OpId user = f.firstUse(value).user;
          if (f[user].opc != accumulator || f[user].block != f[op].block)
            break;
        }
      }
      f.initOperand(total, i + 1, value);
    }
  }

  for (uint32_t i = 0; i != sites.size(); ++i) {
    OpId call = sites[i].call;
    BlockId b = f[call].block;
    if (f.numSuccs(b))
      f.removePred(f.succs(b)[0], f.predIndex(b, 0));
    f.erase(f.last(b));
    f.appendBr(b, f.attachments[call].loc, header);
    f.setPred(header, i + 1, {b, 0});
    f.erase(call);
  }
  stats.tail_recursions += sites.size();
  dt.compute(f);
  removeUnreachable(f, dt.rpo);
  if (total != OpId::None)
    for (BlockId b : dt.rpo) {
      OpId ret = f.last(b);
      if (f[ret].opc != Opcode::Ret)
        continue;
      f.setOperand(ret, 0, f.insert(ret, accumulator, f[total].type, 0, {total, f.operand(ret, 0)}));
    }
  f.removeDead(m);
  return true;
}
} // namespace miniopt
