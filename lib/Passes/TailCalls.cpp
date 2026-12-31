//===- TailCalls.cpp - Mark calls that may reuse the frame ----------------===//
#include "Passes/Passes.h"
#include <utility>

namespace miniopt {
// Finds the calls that get an address in the frame, and the ops after which
// others may know such an address.
void TailCalls::findUses(const Func &f) {
  while (!worklist.empty())
    for (UseRef u : f.uses(worklist.pop())) {
      const Op &user = f[u.user];
      switch (user.opc) {
      case Opcode::Load:
      case Opcode::ICmp:
        continue;
      case Opcode::Store:
        if (u.n == 0)
          states[u.user] |= Escape;
        continue;
      case Opcode::Call:
      case Opcode::Invoke: {
        const CallInfo &info = m.calls[user.extra];
        states[u.user] |= UsesFrame;
        if (!info.mayCapture(u.n))
          continue;
        if (info.writes)
          states[u.user] |= Escape;
        break;
      }
      case Opcode::GEP:
      case Opcode::Phi:
      case Opcode::Select:
      case Opcode::Freeze:
        break;
      default:
        states[u.user] |= Escape;
        continue;
      }
      addAddress(u.user);
    }
}

void TailCalls::addAddress(OpId op) {
  if (states[op] & Address)
    return;
  states[op] |= Address;
  worklist.push(temp, op);
}

bool TailCalls::run(Func &f) {
  states.assign(temp, f.numOps(), 0);
  for (uint32_t i = 0; i != f.num_args; ++i)
    if (f[OpId(i)].flags & ByVal)
      addAddress(OpId(i));
  for (uint32_t b = 0; b != f.numBlocks(); ++b)
    for (OpId op : f.ops(BlockId(b))) {
      const Op &def = f[op];
      if (def.opc == Opcode::Alloca)
        addAddress(op);
      if (def.opc != Opcode::Call)
        continue;
      const CallInfo &info = m.calls[def.extra];
      // For example, setjmp: the frame is needed after a later call.
      if (info.is_pinned)
        return false;
      // For example, llvm.frameaddress.
      if (info.is_intrinsic && !info.speculatable && m.types[def.type].kind == TypeKind::Ptr)
        addAddress(op);
    }
  findUses(f);

  is_escaped.assign(temp, f.numBlocks(), false);
  auto escape = [&](BlockId b) {
    for (BlockId s : f.succs(b))
      if (!std::exchange(is_escaped[s], true))
        blocks.push(temp, s);
  };
  for (uint32_t i = 0; i != states.size(); ++i)
    if (states[OpId(i)] & Escape)
      escape(f[OpId(i)].block);
  while (!blocks.empty())
    escape(blocks.pop());

  bool changed = false;
  for (uint32_t b = 0; b != f.numBlocks(); ++b) {
    if (is_escaped[BlockId(b)])
      continue;
    for (OpId op : f.ops(BlockId(b))) {
      if (states[op] & Escape)
        break;
      if (f[op].opc != Opcode::Call || (states[op] & UsesFrame))
        continue;
      const CallInfo &info = m.calls[f[op].extra];
      // The code generator may make calls of memory intrinsics.
      bool is_call = isMemIntrinsic(info.kind) || (!info.is_intrinsic && info.signature != ~0u);
      if (!is_call || info.no_tail || info.created)
        continue;
      f[op].flags |= Tail;
      ++stats.tail_calls;
      changed = true;
    }
  }
  return changed;
}
} // namespace miniopt
