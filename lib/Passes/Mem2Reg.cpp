//===- Mem2Reg.cpp - Replace stack slots by values ------------------------===//
// Cytron et al., "Efficiently Computing Static Single Assignment Form", with
// phis only where the variable is live.
#include "Passes/Passes.h"

namespace miniopt {
constexpr uint32_t none = ~0u;

bool Mem2Reg::canConvert(TypeId from, TypeId to) const {
  if (from == to)
    return true;
  const TypeInfo &a = m.types[from], &b = m.types[to];
  // Padding bits have no value; two pointer types are two address spaces.
  if (a.bits != b.bits || a.bits != 8 * a.size || a.bits != 8 * b.size)
    return false;
  if (a.kind >= TypeKind::Struct || b.kind >= TypeKind::Struct)
    return false;
  if (a.kind == TypeKind::Ptr || b.kind == TypeKind::Ptr)
    return a.kind == TypeKind::Int || b.kind == TypeKind::Int;
  // A bitcast cannot change a vector of pointers.
  auto has_pointers = [&](const TypeInfo &t) {
    return t.kind == TypeKind::Vector && m.types[t.element].kind == TypeKind::Ptr;
  };
  return !has_pointers(a) && !has_pointers(b);
}

bool Mem2Reg::hasSmallerElements(TypeId a, TypeId b) const {
  auto bits = [&](const TypeInfo &t) { return t.kind == TypeKind::Vector ? m.types[t.element].bits : t.bits; };
  return bits(m.types[a]) < bits(m.types[b]);
}

void Mem2Reg::access(uint32_t v, TypeId type, bool is_store, uint32_t n) {
  Var &x = vars[v];
  if (m.types[type].kind == TypeKind::Struct) {
    x.promotable = false; // SROA promotes the fields.
  } else if (!x.has_type) {
    x.has_type = true;
    x.type = type;
  } else if (!canConvert(type, x.type) || !canConvert(x.type, type)) {
    x.promotable = false;
  } else if (is_store && hasSmallerElements(type, x.type)) {
    // A poison element of a <16 x i8> would make four bytes of a <4 x i32> poison. Nothing casts a vector to a pointer.
    x.type = type;
    x.promotable &= !x.has_pointer;
  }
  x.has_pointer |= m.types[type].kind == TypeKind::Ptr;
  if (is_store) {
    if (x.last_def != n)
      x.defs = links.push(temp, {n, x.defs});
    x.last_def = n;
  } else {
    if (x.last_def != n && x.last_use != n)
      x.exposed_uses = links.push(temp, {n, x.exposed_uses});
    x.last_use = n;
  }
}

// Sets the entries of the loads and stores of the slot of `v` in var_of. Returns
// false if it has other uses, except those that mark its lifetime.
bool Mem2Reg::markAccesses(const Func &f, uint32_t v) {
  OpId alloca = vars[v].alloca;
  for (UseRef u : f.uses(alloca)) {
    const Op &user = f[u.user];
    if (user.opc == Opcode::Load || (user.opc == Opcode::Store && u.n == 1)) {
      if (user.flags & Volatile)
        return false;
      var_of[u.user] = v;
      ++num_marked;
    } else if (user.opc == Opcode::Call) {
      if (!isLifetimeMarker(m.calls[user.extra].kind))
        return false;
    } else {
      return false;
    }
  }
  return true;
}

bool Mem2Reg::collect(Func &f, const DomTree &dt) {
  vars.clear();
  links.clear();
  access_ends.clear();
  var_of.assign(temp, f.numOps(), none);
  slots.clear();
  num_marked = 0;
  bool any = false;
  uint32_t num_left = f.numAllocas();
  for (OpId op = f.first(BlockId(0)); num_left && op != OpId::None; op = f.next(op)) {
    if (f[op].opc != Opcode::Alloca)
      continue;
    --num_left;
    if (f[op].numOperands())
      continue;
    uint32_t v = vars.push(temp, {op, {}, true, false, false, none, none, none, none, 0, 0});
    if (markAccesses(f, v)) {
      any = true;
      continue;
    }
    vars[v].promotable = false;
    for (UseRef u : f.uses(op))
      if (var_of[u.user] == v)
        var_of[u.user] = none;
  }

  if (any) {
    // Which ops are accesses is hard to predict, so no branch depends on it.
    accesses.clear();
    accesses.extend(temp, num_marked + 1);
    uint32_t num = 0;
    for (BlockId b : dt.rpo) {
      for (OpId op : f.ops(b)) {
        accesses[num] = {op, var_of[op]};
        num += var_of[op] != none;
      }
      access_ends.push(temp, num);
    }
    for (uint32_t i = 0, j = 0; i != dt.rpo.size(); ++i)
      for (; j != access_ends[i]; ++j) {
        auto [op, v] = accesses[j];
        access(v, accessedType(f, op), f[op].opc == Opcode::Store, i);
      }
  }

  any = false;
  for (const Var &v : vars) {
    if (v.promotable)
      any = true;
    else
      slots.push(temp, v.alloca);
  }
  return any;
}

void Mem2Reg::placePhis(Func &f, DomTree &dt, uint32_t v) {
  if (vars[v].exposed_uses == none || vars[v].defs == none)
    return;
  dt.requireFrontiers(f);
  uint32_t stamp = v + 1;
  for (uint32_t link = vars[v].defs; link != none; link = links[link].next)
    is_def[links[link].value] = stamp;
  auto mark_live = [&](uint32_t n) {
    if (live_in[n] != stamp) {
      live_in[n] = stamp;
      worklist.push(temp, n);
    }
  };
  for (uint32_t link = vars[v].exposed_uses; link != none; link = links[link].next)
    mark_live(links[link].value);
  while (!worklist.empty())
    for (BlockId p : f.preds(dt.rpo[worklist.pop()]))
      if (is_def[dt.number[p]] != stamp)
        mark_live(dt.number[p]);

  for (uint32_t link = vars[v].defs; link != none; link = links[link].next)
    worklist.push(temp, links[link].value);
  dt.visitFrontiers(temp, worklist, [&](uint32_t n) {
    if (has_phi[n] == stamp || live_in[n] != stamp)
      return false;
    has_phi[n] = stamp;
    BlockId b = dt.rpo[n];
    OpId phi = f.insertPhi(f.first(b), vars[v].type, 0, f.numPreds(b));
    block_phis[n] = new_phis.push(temp, {phi, v, block_phis[n]});
    return is_def[n] != stamp;
  });
}

void Mem2Reg::rename(Func &f, const DomTree &dt) {
  current.assign(temp, vars.size(), OpId::None);
  undo_log.clear();
  scopes.clear();
  auto set_current = [&](uint32_t v, OpId value) {
    undo_log.push(temp, {v, current[v]});
    current[v] = value;
  };
  // Loads that no store reaches have arbitrary bits, but not poison, so that a store to a part of the variable can keep
  // the rest. The freeze is in the entry block: elsewhere SimplifyCFG could not remove a block that only branches.
  Vec<OpId> uninitialized(temp, vars.size(), OpId::None);
  auto get_current = [&](uint32_t v) {
    if (current[v] != OpId::None)
      return current[v];
    if (uninitialized[v] == OpId::None)
      uninitialized[v] =
          f.insert(vars[v].alloca, Opcode::Freeze, vars[v].type, 0, {f.getConst(Opcode::ConstPoison, vars[v].type, 0)});
    return uninitialized[v];
  };
  auto convert = [&](OpId v, TypeId to, OpId before) {
    TypeId from = f[v].type;
    if (from == to)
      return v;
    Opcode opc = Opcode::BitCast;
    if (m.types[from].kind == TypeKind::Ptr)
      opc = Opcode::PtrToInt;
    else if (m.types[to].kind == TypeKind::Ptr)
      opc = Opcode::IntToPtr;
    return f.insert(before, opc, to, 0, {v});
  };

  // The variables of the source in v have this value from here on.
  auto add_records = [&](uint32_t v, OpId value, OpId after, BlockId b) {
    for (uint32_t i = vars[v].first_record; i != vars[v].end_record; ++i) {
      DebugRecord r = debug_records[i];
      r.value = r.offset ? OpId::None : value;
      r.is_address = false;
      f.addRecord(r, after, b);
    }
  };

  for (uint32_t n : dt.preorder) {
    while (!scopes.empty() && scopes.back().leave <= dt.enter[n])
      for (uint32_t mark = scopes.pop().mark; undo_log.size() != mark;) {
        Undo u = undo_log.pop();
        current[u.var] = u.old;
      }
    scopes.push(temp, {dt.leave[n], undo_log.size()});

    BlockId b = dt.rpo[n];
    for (uint32_t p = block_phis[n]; p != none; p = new_phis[p].next) {
      set_current(new_phis[p].var, new_phis[p].phi);
      add_records(new_phis[p].var, new_phis[p].phi, OpId::None, b);
    }
    for (uint32_t i = n ? access_ends[n - 1] : 0; i != access_ends[n]; ++i) {
      auto [op, v] = accesses[i];
      if (!vars[v].promotable)
        continue;
      if (f[op].opc == Opcode::Store) {
        set_current(v, convert(f.operand(op, 0), vars[v].type, op));
        add_records(v, current[v], f.prev(op), b);
      } else {
        f.replaceAllUses(op, convert(get_current(v), f[op].type, op));
      }
      f.erase(op);
    }
    for (uint32_t i = 0; i != f.numSuccs(b); ++i)
      for (uint32_t p = block_phis[dt.number[f.succs(b)[i]]]; p != none; p = new_phis[p].next)
        f.initOperand(new_phis[p].phi, f.predIndex(b, i), get_current(new_phis[p].var));
  }
}

bool Mem2Reg::run(Func &f, DomTree &dt) {
  if (!collect(f, dt))
    return false;
  block_phis.assign(temp, dt.rpo.size(), none);
  live_in.assign(temp, dt.rpo.size(), 0);
  is_def.assign(temp, dt.rpo.size(), 0);
  has_phi.assign(temp, dt.rpo.size(), 0);
  new_phis.clear();
  for (uint32_t v = 0; v != vars.size(); ++v)
    if (vars[v].promotable)
      placePhis(f, dt, v);
  debug_records.clear();
  if (f.hasRecords())
    for (Var &v : vars)
      if (v.promotable) {
        v.first_record = debug_records.size();
        f.takeAddressRecords(v.alloca, debug_records);
        v.end_record = debug_records.size();
      }
  rename(f, dt);
  for (const Var &v : vars)
    if (v.promotable) {
      while (f.hasUses(v.alloca))
        f.erase(f.firstUse(v.alloca).user); // Marks the lifetime.
      f.erase(v.alloca);
    }
  return true;
}
} // namespace miniopt
