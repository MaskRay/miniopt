//===- CallEffects.cpp - What calls of a function read and write ----------===//
#include "Passes/Passes.h"

namespace miniopt {
CallEffects::CallEffects(PassContext &c) : Pass(c), graph(*c.graph) {}

void CallEffects::addAccess(const Func &f, OpId pointer, bool is_write) {
  const MemoryRef ref = aa.getRef(pointer, 0, 0);
  const Opcode object = f[ref.object].opc;
  if (object == Opcode::Alloca || (!is_write && aa.pointsToConstantMemory(ref)))
    return;
  (is_write ? effects.writes : effects.reads) = true;
  effects.arg_mem_only &= object == Opcode::Arg;
}

void CallEffects::addVolatile() {
  effects.may_not_return = effects.reads = effects.writes = true;
  effects.arg_mem_only = false;
}

void CallEffects::addCall(const Func &f, OpId op, bool is_recursive) {
  const CallInfo &info = m.calls[f[op].extra];
  const OperandRange operands = f.operands(op);
  if (isLifetimeMarker(info.kind))
    return;
  if (isMemIntrinsic(info.kind)) {
    if (f.constBits(operands[3]))
      addVolatile();
    addAccess(f, operands[0], true);
    if (info.kind != Intrinsic::Memset)
      addAccess(f, operands[1], false);
    return;
  }
  if (is_recursive) {
    // It does what the rest of the function does, but to its own arguments.
    effects.may_not_return = true;
  } else {
    effects.may_not_return |= info.may_not_return;
    effects.may_unwind |= info.may_unwind && f[op].opc == Opcode::Call;
    effects.may_free |= info.may_free;
    effects.writes_hidden |= info.writes_hidden;
    if (!info.arg_mem_only) {
      effects.reads |= info.reads;
      effects.writes |= info.writes;
      effects.arg_mem_only &= !info.reads && !info.writes;
      return;
    }
  }
  for (OpId v : operands.first(operands.size() - 1)) {
    if (m.types[f[v].type].kind != TypeKind::Ptr)
      continue;
    if (is_recursive) {
      const Opcode object = f[aa.getRef(v, 0, 0).object].opc;
      effects.arg_mem_only &= object == Opcode::Arg || object == Opcode::Alloca;
      continue;
    }
    if (info.reads)
      addAccess(f, v, false);
    if (info.writes)
      addAccess(f, v, true);
  }
}

void CallEffects::run(Func &f) {
  const uint32_t function = graph.indexOf(f);
  if (graph.call_infos[function].empty())
    return;
  dt.require(f);
  aa.init(f);
  effects.arg_mem_only = true;
  effects.reads = effects.writes = effects.writes_hidden = effects.may_not_return = effects.may_unwind =
      effects.may_free = false;
  for (uint32_t i = 0; i != dt.rpo.size(); ++i) {
    // A loop may run forever.
    for (BlockId p : f.preds(dt.rpo[i]))
      effects.may_not_return |= dt.number[p] >= i;
    for (OpId op : f.ops(dt.rpo[i])) {
      const Op &def = f[op];
      if (isAccess(def)) {
        addAccess(f, pointerOf(f, op), def.opc == Opcode::Store);
        if (def.flags & Volatile)
          addVolatile();
      } else if (isCall(def.opc)) {
        addCall(f, op, calleeOf(f, m, op) == function);
      } else if (def.opc == Opcode::Resume) {
        effects.may_unwind = true;
      }
    }
  }
  for (uint32_t i = 0; i != std::min(f.num_args, 32u); ++i)
    if (m.types[f[OpId(i)].type].kind == TypeKind::Ptr && !aa.isCaptured(OpId(i)))
      effects.no_capture |= 1u << i;

  for (uint32_t id : graph.call_infos[function])
    m.calls.update(id, [&](CallInfo &info) {
      info.reads &= effects.reads;
      info.writes &= effects.writes;
      info.writes_hidden &= effects.writes_hidden;
      info.arg_mem_only |= effects.arg_mem_only;
      info.may_not_return &= effects.may_not_return;
      info.may_unwind &= effects.may_unwind;
      info.may_free &= effects.may_free;
      info.no_capture |= effects.no_capture;
    });
}
} // namespace miniopt
