//===- IndVarWiden.cpp - Widen induction variables ------------------------===//
#include "Passes/Loops.h"
#include "Passes/Passes.h"

namespace miniopt {
// Lets the add of a loop that goes on while its result is less than a bound have
// no overflow, unless the first one may have it.
static bool inferNoWrap(Func &f, const ModuleInfo &m, BlockId preheader, BlockId header) {
  Counter c;
  const BlockId latch = f.preds(header)[f.preds(header)[0] == preheader];
  if (!findCounter(f, m, header, latch, c) || c.offset != OpId::None || c.step != 1 || !c.tests_next ||
      f[c.next].opc != Opcode::Add || (c.pred != Pred::ULT && c.pred != Pred::SLT))
    return false;
  // A test of the low bits says nothing about the others.
  if (f[c.bound].type != f[c.next].type)
    return false;
  const uint8_t flag = c.pred == Pred::ULT ? NUW : NSW;
  if (f[c.start].opc == Opcode::ConstInt) {
    const uint64_t max = ~0ull >> (64 - m.types[f[c.start].type].bits);
    if (f.constBits(c.start) == (flag == NUW ? max : max >> 1))
      return false;
  } else {
    // A test before the loop whether the start is less than something.
    if (f.numPreds(preheader) != 1)
      return false;
    const Edge e = f.predEdge(preheader, 0);
    const OpId t = f.last(e.block);
    if (f[t].opc != Opcode::CondBr || f[f.operand(t, 0)].opc != Opcode::ICmp)
      return false;
    const OpId cond = f.operand(t, 0);
    Pred p = getPred(f[cond]);
    if (e.index)
      p = invertPred(p);
    if ((p != c.pred || f.operand(cond, 0) != c.start) && (swapPred(p) != c.pred || f.operand(cond, 1) != c.start))
      return false;
  }
  f[c.next].flags |= flag;
  return true;
}

// Whether `def` gives the wide value of a value computed without overflow.
bool IndVarWiden::isExtension(const Op &def) const {
  return (def.opc == ext || (def.opc == Opcode::ZExt && (def.flags & NNeg))) && def.type == wide_type;
}

// The extension of `v`, which does not change in the loop.
OpId IndVarWiden::extend(Func &f, OpId v) {
  if (wide_of[v] != OpId::None)
    return wide_of[v];
  OpId wide = f.create(ext, wide_type, 0, {&v, 1});
  f.insertBefore(f.last(preheader), wide);
  if (OpId known = simplify(f, m, wide); known != OpId::None) {
    f.erase(wide);
    wide = known;
  }
  wide_of[v] = wide;
  extended.push(temp, v);
  return wide;
}

// `phi`: in the header of `loop`.
bool IndVarWiden::widen(Func &f, uint32_t loop, OpId phi) {
  BlockId header = f[phi].block;
  uint32_t latch = f.preds(header)[0] == preheader;
  OpId next = f.operand(phi, latch);
  auto is_invariant = [&](OpId v) { return !li.contains(loop, f, v); };
  if (f[next].opc != Opcode::Add || !(f[next].flags & no_wrap) || f.operand(next, 0) != phi ||
      !is_invariant(f.operand(next, 1)))
    return false;

  // What is computed from the variable and has an exact wide counterpart.
  narrow.clear();
  auto add = [&](OpId v) {
    index_of[v] = narrow.size();
    narrow.push(temp, {v, false});
  };
  add(phi);
  add(next);
  for (uint32_t i = 0; i != narrow.size(); ++i)
    for (UseRef u : f.uses(narrow[i].op)) {
      const Op &def = f[u.user];
      if (is_invariant(u.user))
        continue;
      if (isExtension(def)) {
        narrow[i].is_extended = true;
      } else if ((def.opc == Opcode::Add || def.opc == Opcode::Sub || def.opc == Opcode::Mul ||
                  (def.opc == Opcode::Shl && !u.n)) &&
                 (def.flags & no_wrap) && index_of[u.user] == ~0u) {
        OpId other = f.operand(u.user, !u.n);
        if (index_of[other] != ~0u || is_invariant(other))
          add(u.user);
      }
    }
  // Only for an extension that goes away.
  for (uint32_t i = narrow.size(); i-- > 2;)
    if (narrow[i].is_extended)
      for (OpId v : f.operands(narrow[i].op))
        if (index_of[v] != ~0u)
          narrow[index_of[v]].is_extended = true;
  bool changed = narrow[0].is_extended || narrow[1].is_extended;
  if (changed)
    replace(f, latch);
  for (Narrow n : narrow)
    index_of[n.op] = ~0u;
  return changed;
}

void IndVarWiden::replace(Func &f, uint32_t latch) {
  OpId phi = narrow[0].op;
  OpId wide_phi = f.createPhi(wide_type, 0, 2);
  f.attachments[wide_phi].loc = f.attachments[phi].loc;
  wide_of[phi] = wide_phi;
  f.initOperand(wide_phi, !latch, extend(f, f.operand(phi, !latch)));
  for (uint32_t i = 1; i != narrow.size(); ++i) {
    if (i > 1 && !narrow[i].is_extended)
      continue;
    OpId v = narrow[i].op;
    OpId x = extend(f, f.operand(v, 0)), y = extend(f, f.operand(v, 1));
    OpId wide = f.insert(v, f[v].opc, wide_type, no_wrap, {x, y});
    wide_of[v] = wide;
  }
  f.initOperand(wide_phi, latch, wide_of[narrow[1].op]);
  f.insertBefore(phi, wide_phi);

  for (Narrow n : narrow) {
    OpId wide = wide_of[n.op];
    if (wide == OpId::None)
      continue;
    // Other users take the low bits.
    OpId low = OpId::None;
    for (UseRef u : f.uses(n.op)) {
      if (index_of[u.user] != ~0u && wide_of[u.user] != OpId::None)
        continue;
      if (isExtension(f[u.user])) {
        f.replaceAllUses(u.user, wide);
        f.erase(u.user);
        ++stats.extensions;
        continue;
      }
      // Extending both sides keeps the unsigned order, and SExt also the other.
      if (f[u.user].opc == Opcode::ICmp && (ext == Opcode::SExt || !isSigned(getPred(f[u.user])))) {
        OpId other = f.operand(u.user, !u.n), wide_other = OpId::None;
        if (f[other].opc == Opcode::ConstInt)
          wide_other = extend(f, other);
        else if (f[other].opc == Opcode::Trunc && (f[other].flags & no_wrap) &&
                 f[f.operand(other, 0)].type == wide_type)
          wide_other = f.operand(other, 0);
        if (wide_other != OpId::None) {
          f.setOperand(u.user, u.n, wide);
          f.setOperand(u.user, !u.n, wide_other);
          if (f[other].opc == Opcode::Trunc && other != low && !f.hasUses(other))
            f.erase(other);
          continue;
        }
      }
      if (low == OpId::None) {
        low = f.create(Opcode::Trunc, f[n.op].type, no_wrap, {&wide, 1});
        f.insertBefore(n.op == phi ? firstNonPhi(f, f[phi].block) : n.op, low);
      }
      f.setOperand(u.user, u.n, low);
    }
  }
  for (Narrow n : narrow)
    if (wide_of[n.op] != OpId::None) {
      f.moveRecords(n.op, wide_of[n.op]);
      f.erase(n.op);
    }
  for (Narrow n : narrow)
    wide_of[n.op] = OpId::None;
  for (OpId v : extended)
    wide_of[v] = OpId::None;
  extended.clear();
  ++stats.widened;
}

bool IndVarWiden::run(Func &f) {
  li.require(f, dt);
  wide_type = m.getIntType(64);
  bool changed = false;
  wide_of.clear();
  index_of.clear();
  // Inner loops first: they extend variables of outer ones.
  for (uint32_t loop = 0; loop != li.loops.size(); ++loop) {
    BlockId header = li.headerOf(loop);
    preheader = li.getPreheader(loop, f);
    if (preheader == BlockId::None || f.numPreds(header) != 2)
      continue;
    changed |= inferNoWrap(f, m, preheader, header);
    for (OpId phi : f.phis(header))
      for (bool is_signed : {true, false}) {
        while (wide_of.size() != f.numOps()) {
          wide_of.push(temp, OpId::None);
          index_of.push(temp, ~0u);
        }
        ext = is_signed ? Opcode::SExt : Opcode::ZExt;
        no_wrap = is_signed ? NSW : NUW;
        if (widen(f, loop, phi)) {
          changed = true;
          break;
        }
      }
  }
  return changed;
}
} // namespace miniopt
