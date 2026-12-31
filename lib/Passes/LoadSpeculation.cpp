//===- LoadSpeculation.cpp - Loads of selected addresses ------------------===//
#include "Passes/LoadSpeculation.h"

namespace miniopt {
// Whether a load like `load` of what `ptr` selects from cannot fault.
bool LoadSpeculation::canLoad(const Func &f, OpId ptr, OpId load, unsigned &budget) {
  // Each use of a select by another one doubles the loads.
  if (!budget--)
    return false;
  if (f[ptr].opc == Opcode::Select) {
    // For other uses, the slots would stay.
    for (UseRef u : f.uses(ptr))
      if (f[u.user].opc != Opcode::Select && (f[u.user].opc != Opcode::Load || (f[u.user].flags & Volatile)))
        return false;
    return canLoad(f, f.operand(ptr, 1), load, budget) && canLoad(f, f.operand(ptr, 2), load, budget);
  }
  const uint64_t size = m.types[f[load].type].size;
  const MemoryRef ref = aa.getRef(ptr, size, 0);
  for (unsigned align = (f[load].flags & AlignMask) + 1; align--;)
    if (aa.isDereferenceable(ref, align, f[load].block)) {
      alignments.push(temp, align);
      return true;
    }
  // An access before it did not fault.
  unsigned limit = 32;
  for (OpId op = f.prev(load); op != OpId::None && limit--; op = f.prev(op)) {
    const Op &def = f[op];
    if (def.opc == Opcode::Call && m.calls[def.extra].may_free)
      return false;
    if ((def.opc != Opcode::Load && def.opc != Opcode::Store) || pointerOf(f, op) != ptr)
      continue;
    // An i48 has a size of 8 but accesses 6 bytes.
    const TypeId accessed = accessedType(f, op);
    if (accessed == f[load].type || (m.types[accessed].bits + 7) / 8 >= size) {
      alignments.push(temp, def.flags & AlignMask);
      return true;
    }
  }
  return false;
}

OpId LoadSpeculation::insertLoads(Func &f, OpId ptr, OpId load, uint32_t &num_loads) {
  const TypeId t = f[load].type;
  if (f[ptr].opc != Opcode::Select)
    return f.insert(load, Opcode::Load, t, alignments[num_loads++], {ptr});
  const OpId x = insertLoads(f, f.operand(ptr, 1), load, num_loads);
  const OpId y = insertLoads(f, f.operand(ptr, 2), load, num_loads);
  return f.insert(load, Opcode::Select, t, 0, {f.operand(ptr, 0), x, y});
}

OpId LoadSpeculation::run(Func &f, OpId load) {
  const OpId ptr = f.operand(load, 0);
  if (f[ptr].opc != Opcode::Select)
    return OpId::None;
  if (!is_ready)
    aa.init(f);
  is_ready = true;
  alignments.clear();
  unsigned budget = 32;
  if (!canLoad(f, ptr, load, budget))
    return OpId::None;
  uint32_t num_loads = 0;
  return insertLoads(f, ptr, load, num_loads);
}
} // namespace miniopt
