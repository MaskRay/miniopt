//===- LoopVectorize.cpp - Run iterations of loops in vectors -------------===//
#include "Passes/Passes.h"
#include "Passes/Simplify.h"
#include <algorithm>
#include <cmath>

namespace miniopt {
// The operator that joins the results of several copies of a reduction by
// `opc`, or Dead if there is none.
static Opcode joinOf(Opcode opc) {
  switch (opc) {
  case Opcode::Sub:
    return Opcode::Add;
  case Opcode::FSub:
    return Opcode::FAdd;
  case Opcode::Add:
  case Opcode::Mul:
  case Opcode::And:
  case Opcode::Or:
  case Opcode::Xor:
  case Opcode::FAdd:
  case Opcode::FMul:
    return opc;
  default:
    return Opcode::Dead;
  }
}

const Induction *LoopVectorize::inductionOf(OpId phi) const {
  for (const Induction &i : inductions)
    if (i.phi == phi)
      return &i;
  return nullptr;
}

// Assumes that what `next` adds to `phi` is 1 if the loop needs an induction
// there: other ops use it. What is computed or changes in an outer loop, as in
// sieves and fast Fourier transforms, is mostly greater.
void LoopVectorize::assumeUnitStep(const Func &f, OpId phi, OpId next) {
  if ((f[next].opc != Opcode::Add && f[next].opc != Opcode::GEP) || f.operand(next, 0) != phi)
    return;
  const OpId by = f.operand(next, 1);
  OpId from = by;
  while (f[from].opc == Opcode::SExt || f[from].opc == Opcode::ZExt)
    from = f.operand(from, 0);
  auto is_used = [&](OpId v, OpId known) {
    for (UseRef u : f.uses(v))
      if (isInLoop(f, u.user) && u.user != known)
        return true;
    return false;
  };
  if ((f[from].opc == Opcode::Arg || f[from].opc == Opcode::Load) && !isInLoop(f, by) && !contains(steps, by) &&
      (is_used(phi, next) || is_used(next, phi)))
    steps.push(temp, by);
}

// Sorts the phis of the loop into inductions and reductions. Returns whether
// there are no others.
bool LoopVectorize::findPhis(const Func &f) {
  inductions.clear();
  steps.clear();
  reductions.clear();
  chain.clear();
  Vec<Reduction> others;
  bool has_other = false;
  for (OpId phi : f.phis(b)) {
    OpId next = f.operand(phi, !entry), start = f.operand(phi, entry);
    if (!isInLoop(f, next) || next == phi) {
      has_other = true;
      continue;
    }
    assumeUnitStep(f, phi, next);
    if (Induction i; findInduction(f, m, phi, entry, i, steps)) {
      inductions.push(temp, i);
      continue;
    }

    Reduction r{phi, next, start, Opcode::Dead, Pred::EQ};
    const uint32_t old_size = chain.size();
    if (!findMinMax(f, r) && !findChain(f, r)) {
      chain.shrink(old_size);
      if (!findOrdered(f, r)) {
        others.push(temp, r);
        continue;
      }
    }
    reductions.push(temp, r);
  }
  for (Reduction &r : others)
    if (findLast(f, r))
      reductions.push(temp, r);
    else
      has_other = true;
  return !has_other;
}

// Whether only the phi uses `r.next` in the loop.
bool LoopVectorize::feedsOnlyPhi(const Func &f, const Reduction &r) const {
  for (UseRef u : f.uses(r.next))
    if (isInLoop(f, u.user) && u.user != r.phi)
      return false;
  return true;
}

// LLVM's predicates of fcmp.
constexpr unsigned OEQ = 1, OGT = 2, OLT = 4, FTrue = 15;

// Whether `r` is the least or the greatest of its start and other numbers.
bool LoopVectorize::findMinMax(const Func &f, Reduction &r) const {
  if (f[r.next].opc != Opcode::Select)
    return false;
  OpId cmp = f.operand(r.next, 0), x = f.operand(r.next, 1);
  const bool is_float = f[cmp].opc == Opcode::FCmp, is_phi_first = x == r.phi;
  if (!isInLoop(f, cmp) || (f[cmp].opc != Opcode::ICmp && !is_float) || !f.hasOneUse(cmp))
    return false;
  if (is_phi_first)
    x = f.operand(r.next, 2);
  else if (f.operand(r.next, 2) != r.phi)
    return false;
  const bool is_swapped = f.operand(cmp, 0) == x && f.operand(cmp, 1) == r.phi;
  if (!is_swapped && (f.operand(cmp, 0) != r.phi || f.operand(cmp, 1) != x))
    return false;
  for (UseRef u : f.uses(r.phi))
    if (u.user != cmp && u.user != r.next)
      return false;
  if (x == r.phi || !feedsOnlyPhi(f, r))
    return false;
  if (is_float) {
    // When it takes x. A NaN is never taken, and stays if it is the start.
    const unsigned pred = f[cmp].flags >> PredShift, takes = is_phi_first ? FTrue - pred : pred;
    if (takes != OLT && takes != OGT)
      return false;
    const bool is_max = is_swapped == (takes == OGT);
    // The first of two zeros with different signs stays.
    const uint64_t sign = 1ull << (m.types[f[x].type].bits - 1);
    const bool is_positive = (f[x].opc == Opcode::Call && m.calls[f[x].extra].kind == Intrinsic::FAbs) ||
                             (f[x].opc == Opcode::FMul && f.operand(x, 0) == f.operand(x, 1));
    r.has_unknown_zero = !is_positive && (f[r.start].opc != Opcode::ConstFP ||
                                          (f.constBits(r.start) & ~sign && !(f.constBits(r.start) & sign) != is_max));
    if (r.has_unknown_zero && std::ranges::any_of(body, [&](OpId op) { return f[op].opc == Opcode::Store; }))
      return false;
    r.join = Opcode::Select, r.keeps = is_max ? Pred::SGT : Pred::SLT;
    return true;
  }
  Pred keeps = getPred(f[cmp]);
  if (!is_phi_first)
    keeps = invertPred(keeps);
  if (is_swapped)
    keeps = swapPred(keeps);
  if (isEquality(keeps))
    return false;
  r.join = Opcode::Select, r.keeps = keeps;
  return true;
}

// Whether `r` is an induction in the last iteration that fulfills a condition.
// If each value of it is at least the start of `r`, that is the greatest.
bool LoopVectorize::findLast(const Func &f, Reduction &r) const {
  if (f[r.next].opc != Opcode::Select || !f.hasOneUse(r.phi) || f[r.start].opc != Opcode::ConstInt ||
      !feedsOnlyPhi(f, r))
    return false;
  const OpId x = f.operand(r.next, f.operand(r.next, 1) == r.phi ? 2 : 1);
  if (!isInLoop(f, x))
    return false;
  const Induction *i = f[x].opc == Opcode::Trunc && f[x].flags & NSW ? inductionOf(f.operand(x, 0)) : inductionOf(x);
  if (!i || !(f[i->next].flags & NSW) || f[i->start].opc != Opcode::ConstInt)
    return false;
  const int64_t start = signExtend(f.constBits(r.start), m.types[f[r.start].type].bits),
                first = signExtend(f.constBits(i->start), m.types[f[i->start].type].bits);
  r.join = Opcode::Select, r.keeps = i->step > 0 ? Pred::SGT : Pred::SLT, r.is_last = true;
  return i->step > 0 ? start <= first : start >= first;
}

// Whether `r` is phi op x op y ..., where selects may skip some of the ops and
// nothing else uses a value on the way.
bool LoopVectorize::findChain(const Func &f, Reduction &r) {
  const uint32_t begin = chain.size();
  auto is_in_chain = [&](OpId v) { return contains(chain.slice(begin, chain.size() - begin), v); };
  chain.push(temp, r.phi);
  for (uint32_t i = begin; i != chain.size(); ++i) {
    OpId v = chain[i];
    for (UseRef u : f.uses(v)) {
      const Op &user = f[u.user];
      if (v == r.next && (u.user == r.phi || user.block != b))
        continue;
      if (user.block != b)
        return false;
      if (user.opc == Opcode::Select) {
        if (!u.n)
          return false;
      } else {
        Opcode opc = joinOf(user.opc);
        if (opc == Opcode::Dead || (r.join != Opcode::Dead && opc != r.join) || (user.opc != opc && u.n) ||
            f.operand(u.user, 0) == f.operand(u.user, 1) || is_in_chain(u.user) ||
            (m.types[user.type].kind == TypeKind::Float && !(user.flags & 1))) // reassoc
          return false;
        r.join = opc;
      }
      if (!is_in_chain(u.user))
        chain.push(temp, u.user);
      if (chain.size() - begin > max_chain)
        return false;
    }
  }
  for (uint32_t i = begin; i != chain.size(); ++i)
    if (f[chain[i]].opc == Opcode::Select &&
        !(is_in_chain(f.operand(chain[i], 1)) && is_in_chain(f.operand(chain[i], 2))))
      return false;
  return r.join != Opcode::Dead && is_in_chain(r.next);
}

// Whether `r` is a chain of floating-point ops, which have to run in this order.
// Their other operands can be vectors.
bool LoopVectorize::findOrdered(const Func &f, Reduction &r) {
  r.join = Opcode::Dead;
  r.first_op = chain.size();
  for (OpId v = r.phi; v != r.next; chain.push(temp, v)) {
    if (!f.hasOneUse(v))
      return false;
    UseRef u = f.firstUse(v);
    const Op &user = f[u.user];
    bool is_sum = user.opc == Opcode::Call && m.calls[user.extra].kind == Intrinsic::FMulAdd && u.n == 2;
    if (user.block != b || !(joinOf(user.opc) == Opcode::FAdd || user.opc == Opcode::FMul || is_sum))
      return false;
    v = u.user;
  }
  r.num_ops = chain.size() - r.first_op;
  return feedsOnlyPhi(f, r);
}

// Adds `v` * `factor` to the address `a`. Returns false if it does not
// change by the same step in each iteration.
bool LoopVectorize::addToAddress(const Func &f, OpId v, uint64_t factor, Access &a, unsigned depth) {
  const Op &def = f[v];
  if (m.types[def.type].bits != 64)
    return false;
  auto is_const = [&](OpId x) { return f[x].opc == Opcode::ConstInt; };
  if (def.opc == Opcode::ConstInt) {
    a.offset += f.constBits(v) * factor;
    return true;
  }
  if (def.opc == Opcode::ConstSymbol) {
    OpId first = v;
    for (OpId s : symbols)
      if (f[s].extra == def.extra)
        first = s;
    if (first == v)
      symbols.push(temp, v);
    a.offset += (int64_t(f.symbolOffset(v)) - f.symbolOffset(first)) * factor;
    terms.push(temp, {first, factor});
    return true;
  }
  if (depth)
    switch (def.opc) {
    case Opcode::Phi:
      if (const Induction *i = isInLoop(f, v) ? inductionOf(v) : nullptr) {
        a.step += i->step * factor;
        return addToAddress(f, i->start, factor, a, depth - 1);
      }
      break;
    case Opcode::Or:
      if (!(def.flags & Disjoint))
        break;
      [[fallthrough]];
    case Opcode::Add:
      return addToAddress(f, f.operand(v, 0), factor, a, depth - 1) &&
             addToAddress(f, f.operand(v, 1), factor, a, depth - 1);
    case Opcode::Sub:
      return addToAddress(f, f.operand(v, 0), factor, a, depth - 1) &&
             addToAddress(f, f.operand(v, 1), -factor, a, depth - 1);
    case Opcode::Mul:
      if (is_const(f.operand(v, 1)))
        return addToAddress(f, f.operand(v, 0), factor * f.constBits(f.operand(v, 1)), a, depth - 1);
      break;
    case Opcode::Shl:
      if (is_const(f.operand(v, 1)) && f.constBits(f.operand(v, 1)) < 64)
        return addToAddress(f, f.operand(v, 0), factor << f.constBits(f.operand(v, 1)), a, depth - 1);
      break;
    case Opcode::GEP:
      if (m.types[f[f.operand(v, 1)].type].bits != 64)
        break;
      return addToAddress(f, f.operand(v, 0), factor, a, depth - 1) &&
             addToAddress(f, f.operand(v, 1), factor * def.extra, a, depth - 1);
    default:
      break;
    }
  if (isInLoop(f, v))
    return false;
  terms.push(temp, {v, factor});
  return true;
}

// Finds the addresses that `op`, a Load or Store, accesses.
bool LoopVectorize::addAccess(const Func &f, OpId op) {
  bool is_store = f[op].opc == Opcode::Store;
  uint32_t size = m.types[is_store ? f[f.operand(op, 0)].type : f[op].type].size;
  Access a{op, OpId::None, terms.size(), 0, 0, 0, size, accesses.size()};
  if (!addToAddress(f, f.operand(op, is_store), 1, a, 8))
    return false;
  // Accesses of one op in different iterations do not overlap.
  if (a.step ? uint64_t(a.step < 0 ? -a.step : a.step) < size : is_store)
    return false;

  Term *begin = terms.begin() + a.terms;
  std::sort(begin, terms.end(), [](Term x, Term y) { return x.value < y.value; });
  uint32_t n = a.terms;
  for (uint32_t i = a.terms; i != terms.size(); ++i)
    if (n != a.terms && terms[n - 1].value == terms[i].value)
      terms[n - 1].factor += terms[i].factor;
    else
      terms[n++] = terms[i];
  while (terms.size() != n)
    terms.pop();
  a.num_terms = n - a.terms;
  for (Term t : terms.slice(a.terms, a.num_terms))
    if (m.types[f[t.value].type].kind == TypeKind::Ptr) {
      if (a.object != OpId::None || t.factor != 1)
        return false;
      a.object = t.value;
    }
  if (a.object == OpId::None)
    return false;

  auto own = terms.slice(a.terms, a.num_terms);
  for (const Access &x : accesses) {
    if (x.step == a.step && std::ranges::equal(own, terms.slice(x.terms, x.num_terms), [](Term s, Term t) {
          return s.value == t.value && s.factor == t.factor;
        })) {
      a.group = x.group;
      break;
    }
  }
  accesses.push(temp, a);
  return true;
}

// Finds how many iterations can run at once, and which groups of accesses must
// not overlap for that.
bool LoopVectorize::checkDependences(const Func &f) {
  max_lanes = 32;
  checks.clear();
  for (uint32_t y = 0; y != accesses.size(); ++y)
    for (uint32_t x = 0; x != y; ++x) {
      const Access &a = accesses[x], &c = accesses[y];
      bool is_store = f[a.op].opc == Opcode::Store;
      if (!is_store && f[c.op].opc != Opcode::Store)
        continue;
      if (a.group == c.group) {
        // Lanes of a run before c of earlier iterations. Find the first iteration
        // of a after one of c in which it accesses the same memory.
        int64_t distance = a.offset - c.offset, step = a.step, before = a.size, after = c.size;
        if (step < 0)
          distance = -distance, step = -step, std::swap(before, after);
        uint64_t n = distance > -before ? 1 : uint64_t(-before - distance) / step + 1;
        if (int64_t(distance + n * step) >= after || n >= max_lanes)
          continue;
        // A load is slow if parts of it come from two recent stores.
        uint32_t lanes = std::bit_floor(uint32_t(n));
        while (!is_store && n % lanes && n / lanes < 8)
          lanes /= 2;
        max_lanes = std::min(max_lanes, lanes);
        continue;
      }
      // Later iterations of a run before c. The tag tells only that a load does not
      // read what an earlier store of another type wrote.
      if (!aa.mayAlias(aa.getRef(a.object, 0, is_store ? 0 : f[a.op].extra), aa.getRef(c.object, 0, f[c.op].extra)))
        continue;
      const Check check{std::min(a.group, c.group), std::max(a.group, c.group)};
      if (std::ranges::none_of(checks, [&](Check k) { return k.a == check.a && k.b == check.b; }))
        checks.push(temp, check);
    }
  return max_lanes > 1 && checks.size() + steps.size() <= max_checks;
}

// Whether `op` has a counterpart on vectors.
bool LoopVectorize::canWiden(const Func &f, OpId op) const {
  auto is_element = [&](TypeId t) {
    const TypeInfo &type = m.types[t];
    return type.kind == TypeKind::Float ||
           (type.kind == TypeKind::Int && (type.bits == 1 || type.bits == 8 * type.size));
  };
  const Op &def = f[op];
  if (def.opc == Opcode::Store)
    return is_element(f[f.operand(op, 0)].type) && m.types[f[f.operand(op, 0)].type].bits > 1;
  if (!is_element(def.type))
    return false;
  switch (def.opc) {
  case Opcode::UDiv:
  case Opcode::SDiv:
  case Opcode::URem:
  case Opcode::SRem:
  case Opcode::FRem:
  case Opcode::PtrToInt:
  case Opcode::PtrToAddr:
    return false;
  case Opcode::Load:
    return m.types[def.type].bits > 1;
  case Opcode::Call:
    return m.calls[def.extra].kind == Intrinsic::FMulAdd || m.calls[def.extra].kind == Intrinsic::FAbs;
  case Opcode::FNeg:
  case Opcode::ICmp:
  case Opcode::FCmp:
  case Opcode::Select:
    break;
  case Opcode::Phi:
    return m.types[def.type].bits > 1;
  default:
    if (!isBinary(def.opc) && !isCast(def.opc))
      return false;
  }
  return std::ranges::all_of(f.operands(op), [&](OpId v) { return is_element(f[v].type); });
}

// Finds which ops the vector loop needs as vectors, and which as the value of
// their first lane.
bool LoopVectorize::markNeeds(const Func &f) {
  needs.assign(temp, body.size(), 0);
  auto mark = [&](OpId v, uint8_t need) {
    if (isInLoop(f, v))
      needs[index_of[v]] |= need;
  };
  for (const Reduction &r : reductions) {
    if (r.join != Opcode::Dead)
      mark(r.next, Vector);
    for (uint32_t i = 0; i != r.num_ops; ++i)
      for (OpId v : f.operands(chain[r.first_op + i]))
        if (v != (i ? chain[r.first_op + i - 1] : r.phi))
          mark(v, Vector);
  }
  live_outs.clear();
  for (OpId op : body)
    for (UseRef u : f.uses(op))
      if (!isInLoop(f, u.user)) {
        if (std::ranges::none_of(inductions, [&](const Induction &x) { return x.phi == op || x.next == op; }) &&
            std::ranges::none_of(reductions, [&](const Reduction &r) { return r.next == op; }))
          mark(op, Vector);
        live_outs.push(temp, op);
        break;
      }
  for (const Reduction &r : reductions)
    if (contains(live_outs, r.phi))
      return false;

  for (uint32_t i = body.size(); i--;) {
    OpId op = body[i];
    const Op &def = f[op];
    if (def.opc == Opcode::Store) {
      needs[i] |= Vector;
      mark(f.operand(op, 1), Scalar);
      mark(f.operand(op, 0), Vector);
    }
    if (needs[i] & Vector) {
      if (!canWiden(f, op))
        return false;
      if (def.opc == Opcode::Load) {
        mark(f.operand(op, 0), Scalar);
      } else if (def.opc == Opcode::Trunc && isInLoop(f, f.operand(op, 0)) && inductionOf(f.operand(op, 0))) {
        // An induction of its own.
      } else if (def.opc != Opcode::Phi && def.opc != Opcode::Store) {
        for (OpId v : f.operands(op))
          mark(v, Vector);
      }
    }
    if (needs[i] & Scalar) {
      if (def.opc == Opcode::Load || def.opc == Opcode::Call)
        return false;
      if (def.opc == Opcode::Phi) {
        if (!inductionOf(op))
          return false;
      } else {
        for (OpId v : f.operands(op))
          mark(v, Scalar);
      }
    }
  }
  return true;
}

// Roughly the number of instructions for `op` on `lanes` values with SSE2.
uint32_t LoopVectorize::cost(const Func &f, OpId op, uint32_t lanes) const {
  const Op &def = f[op];
  auto bits_of = [&](OpId v) { return m.types[f[v].type].bits; };
  auto regs = [&](uint32_t bits) { return std::max(1u, lanes * bits / 128); };
  bool is_vector = lanes > 1;
  uint32_t bits = def.opc == Opcode::Store ? bits_of(f.operand(op, 0)) : m.types[def.type].bits, n = regs(bits);
  bool is_int = m.types[def.type].kind == TypeKind::Int;
  auto by_width = [&](uint32_t c8, uint32_t c16, uint32_t c32, uint32_t c64) {
    return !is_vector ? 1 : n * (bits <= 8 ? c8 : bits == 16 ? c16 : bits == 32 ? c32 : c64);
  };
  switch (def.opc) {
  case Opcode::GEP:
    return 0;
  case Opcode::Phi:
    return is_vector && inductionOf(op) ? n : 0;
  case Opcode::Mul:
    return by_width(12, 1, 6, 8);
  case Opcode::Shl:
  case Opcode::LShr:
  case Opcode::AShr:
    if (isInLoop(f, f.operand(op, 1)))
      return by_width(30, 14, 10, 4);
    return def.opc == Opcode::AShr ? by_width(4, 1, 1, 4) : by_width(2, 1, 1, 1);
  case Opcode::FDiv:
    return 4 * n;
  case Opcode::ICmp: {
    if (!is_vector)
      return 1;
    bits = bits_of(f.operand(op, 0));
    n = regs(bits);
    Pred p = getPred(def);
    bool is_unsigned = p >= Pred::UGT && p <= Pred::ULE;
    return p == Pred::EQ || p == Pred::NE ? by_width(1, 1, 1, 3) : by_width(1, 1, 1, 7) + 2 * n * is_unsigned;
  }
  case Opcode::FCmp:
    return is_vector ? regs(bits_of(f.operand(op, 0))) : 1;
  case Opcode::Select: {
    if (!is_vector)
      return 1;
    // The mask has the width of what was compared.
    uint32_t mask = 0;
    if (OpId c = f.operand(op, 0); isInLoop(f, c) && (f[c].opc == Opcode::ICmp || f[c].opc == Opcode::FCmp))
      if (uint32_t from = bits_of(f.operand(c, 0)); from != bits)
        mask = 2 * std::max(regs(from), n);
    return 3 * n + mask;
  }
  case Opcode::Trunc:
    return is_vector && bits > 1 ? 2 * regs(bits_of(f.operand(op, 0))) - 1 : 0;
  case Opcode::ZExt:
    return n;
  case Opcode::SExt:
    return is_vector ? 2 * n : 1;
  case Opcode::SIToFP:
  case Opcode::UIToFP: {
    uint32_t from = bits_of(f.operand(op, 0));
    if (!is_vector)
      return 1;
    if (from == 64)
      return 5 * lanes;
    return from == 32 ? (def.opc == Opcode::SIToFP ? n : 5 * n) : 3 * n;
  }
  case Opcode::FPToSI:
  case Opcode::FPToUI:
    if (!is_vector)
      return 1;
    return bits == 32 && def.opc == Opcode::FPToSI ? regs(bits_of(f.operand(op, 0))) : 4 * lanes;
  case Opcode::FPTrunc:
    return regs(bits_of(f.operand(op, 0)));
  case Opcode::Call:
    return m.calls[def.extra].kind == Intrinsic::FMulAdd ? 2 * n : n;
  default:
    return is_int && is_vector ? by_width(1, 1, 1, 1) : n;
  }
}

// Sets width and parts to the fastest choice. Returns false if that is the
// scalar loop.
bool LoopVectorize::chooseWidth(const Func &f, uint64_t count) {
  auto cost_of = [&](uint32_t lanes) {
    uint32_t sum = 0;
    for (uint32_t i = 0; i != body.size(); ++i)
      if (needs[i] & Vector) {
        sum += cost(f, body[i], lanes);
        if (lanes > 1 && isAccess(f[body[i]]))
          for (const Access &a : accesses)
            if (a.op == body[i] && a.step && a.step != int64_t(a.size))
              // Reversed, or one access and an insertion or extraction per lane.
              sum += a.step == -int64_t(a.size) ? std::max(1u, lanes * a.size / 16) : lanes * (a.size == 1 ? 4 : 2);
      }
    // Each lane is extracted.
    for (const Reduction &r : reductions)
      sum += r.num_ops * (lanes > 1 ? 2 * lanes : 1);
    return sum;
  };
  // The narrowest values fill a register.
  uint32_t max_width = 2;
  for (uint32_t i = 0; i != body.size(); ++i)
    if (OpId op = body[i]; needs[i] & Vector)
      if (uint32_t bits = m.types[accessedType(f, op)].bits; bits >= 8)
        max_width = std::max(max_width, 128 / bits);
  constexpr double overhead = 2;
  // A floating-point reduction waits 3 cycles for the iteration before, in which
  // about 15 instructions run.
  auto latency = [&](uint32_t lanes) {
    uint32_t ops = 0;
    for (const Reduction &r : reductions)
      if (m.types[f[r.phi].type].kind == TypeKind::Float)
        ops = std::max(ops, r.num_ops ? r.num_ops * lanes : 1);
    return 15. * ops;
  };
  const double scalar = std::max(cost_of(1) + overhead, latency(1)), iterations = count ? count : 100,
               check = 4 * checks.size() + 2 * steps.size();
  double best = iterations * scalar;
  width = 0;
  for (uint32_t w = 2; w <= max_width && w <= max_lanes; w *= 2) {
    uint32_t vector = cost_of(w);
    for (uint32_t p = 1; p <= 2 && w * p <= max_lanes; ++p) {
      uint32_t lanes = w * p;
      const double time = std::max(vector * p + overhead, latency(lanes));
      if ((count && lanes > count) || (p > 1 && vector > max_interleaved))
        continue;
      double setup = reductions.size() * 2 * std::bit_width(w) + 6;
      double rest = count ? count % lanes : (lanes - 1) / 2.0;
      double total = (iterations - rest) / lanes * time + rest * scalar + setup;
      if (total + (count ? check : 0) >= best)
        continue;
      best = total + (count ? check : 0), width = w, parts = p;
      // The checks are paid for, and lose less than a tenth if they fail.
      double saved = lanes * scalar - time;
      min_count = lanes * std::max(1., std::ceil((setup + check) / saved));
      min_count = std::max(min_count, uint32_t(10 * check / scalar));
    }
  }
  return width != 0;
}

OpId LoopVectorize::append(Func &f, BlockId to, Opcode opc, TypeId type, unsigned flags, std::span<const OpId> operands,
                           uint32_t extra) {
  OpId op = f.create(opc, type, flags, operands, extra);
  f.attachments[op].loc = loc;
  f.append(to, op);
  return op;
}

// Returns a value or constant that exists already if it is the same.
OpId LoopVectorize::emit(Func &f, BlockId to, Opcode opc, TypeId type, unsigned flags,
                         std::initializer_list<OpId> operands, uint32_t extra) {
  OpId op = append(f, to, opc, type, flags, operands, extra);
  if (type != f.void_type && m.types[type].kind != TypeKind::Vector && opc != Opcode::ExtractElement &&
      opc != Opcode::Load)
    if (OpId known = simplify(f, m, op); known != OpId::None) {
      f.erase(op);
      return known;
    }
  return op;
}

// A binary operator without flags.
OpId LoopVectorize::emit(Func &f, BlockId to, Opcode opc, OpId x, OpId y) {
  return emit(f, to, opc, f[x].type, 0, {x, y});
}

OpId LoopVectorize::emit(Func &f, BlockId to, Pred p, OpId x, OpId y) {
  const bool is_vector = m.types[f[x].type].kind == TypeKind::Vector;
  const TypeId bool_type = m.getIntType(1);
  return emit(f, to, Opcode::ICmp, is_vector ? m.getVectorType(bool_type, width) : bool_type, predFlags(p), {x, y});
}

// The address `v` * `by` bytes after `ptr`.
OpId LoopVectorize::emitGEP(Func &f, BlockId to, OpId ptr, OpId v, uint64_t by) {
  return emit(f, to, Opcode::GEP, f[ptr].type, 0, {ptr, emit(f, to, Opcode::Mul, v, getInt(f, by))}, 1);
}

// The number of the last iteration, from 0.
OpId LoopVectorize::emitLast(Func &f, BlockId to) {
  auto as_int = [&](OpId v) {
    return m.types[f[v].type].kind == TypeKind::Ptr ? emit(f, to, Opcode::PtrToInt, int64_type, 0, {v}) : v;
  };
  OpId start = as_int(counter.start), limit = as_int(counter.bound);
  TypeId type = f[limit].type;
  if (f[start].type != type)
    start = emit(f, to, Opcode::Trunc, type, 0, {start});
  auto get = [&](uint64_t x) { return getInt(f, type, x); };
  // The first value that is tested, and the first that ends the loop.
  OpId first = counter.tests_next ? emit(f, to, Opcode::Add, start, get(counter.step)) : start;
  const Pred pred = counter.pred;
  if (pred == Pred::ULE || pred == Pred::SLE)
    limit = emit(f, to, Opcode::Add, limit, get(1));
  else if (pred == Pred::UGE || pred == Pred::SGE)
    limit = emit(f, to, Opcode::Sub, limit, get(1));
  if (pred != Pred::NE) {
    Pred before =
        counter.step > 0 ? (isSigned(pred) ? Pred::SLT : Pred::ULT) : (isSigned(pred) ? Pred::SGT : Pred::UGT);
    OpId again = emit(f, to, before, first, limit);
    limit = emit(f, to, Opcode::Select, type, 0, {again, limit, first});
  }
  OpId distance = counter.step > 0 ? emit(f, to, Opcode::Sub, limit, first) : emit(f, to, Opcode::Sub, first, limit);
  if (type != int64_type)
    distance = emit(f, to, Opcode::ZExt, int64_type, 0, {distance});
  uint64_t step = counter.step > 0 ? counter.step : -counter.step;
  if (pred != Pred::NE)
    distance = emit(f, to, Opcode::Add, distance, getInt(f, step - 1));
  return std::has_single_bit(step) ? emit(f, to, Opcode::LShr, distance, getInt(f, std::countr_zero(step)))
                                   : emit(f, to, Opcode::UDiv, distance, getInt(f, step));
}

// How often the loop runs, or 0 if that is not known to fit 64 bits.
OpId LoopVectorize::emitCount(Func &f, BlockId to) { return emit(f, to, Opcode::Add, emitLast(f, to), getInt(f, 1)); }

// The address of `a` in the first iteration without its constant offset.
OpId LoopVectorize::emitBase(Func &f, BlockId to, const Access &a) {
  OpId base = a.object;
  for (uint32_t i = 0; i != a.num_terms; ++i)
    if (Term t = terms[a.terms + i]; t.value != a.object)
      base = emitGEP(f, to, base, t.value, t.factor);
  return base;
}

// Finds the distances from the addresses of group `c.a` to those of `c.b` at
// which one of them, in a later lane, accesses what the other does in an earlier
// one. Returns false if the distance changes in the loop.
bool LoopVectorize::findDistances(const Func &f, Check c, int64_t &low, int64_t &high) const {
  const int64_t step = accesses[c.a].step, last_lane = step * (width * parts - 1);
  if (!step || step != accesses[c.b].step)
    return false;
  low = INT64_MAX, high = INT64_MIN;
  for (uint32_t i = 0; i != accesses.size(); ++i)
    for (uint32_t j = 0; j != i; ++j) {
      const Access &x = accesses[j], &y = accesses[i];
      const bool is_up = x.group == c.a && y.group == c.b;
      if ((!is_up && (x.group != c.b || y.group != c.a)) ||
          (f[x.op].opc != Opcode::Store && f[y.op].opc != Opcode::Store))
        continue;
      // From x to y, which runs after it.
      const int64_t offset = x.offset - y.offset;
      const int64_t from = offset + std::min(step, last_lane) - y.size + 1;
      const int64_t to = offset + std::max(step, last_lane) + x.size - 1;
      low = std::min(low, is_up ? from : -to);
      high = std::max(high, is_up ? to : -from);
    }
  return true;
}

// Whether the memory that the loop accesses overlaps in one of the checks in a way
// that matters, or a step is not 1.
OpId LoopVectorize::emitChecks(Func &f, BlockId to, OpId count) {
  OpId last = emit(f, to, Opcode::Add, count, getInt(f, ~0ull));
  auto get_range = [&](uint32_t group) {
    if (ranges[group].begin != OpId::None)
      return ranges[group];
    const Access &a = accesses[group];
    int64_t min = a.offset, max = a.offset + a.size;
    for (const Access &x : accesses)
      if (x.group == group) {
        min = std::min(min, int64_t(x.offset));
        max = std::max(max, int64_t(x.offset + x.size));
      }
    OpId base = emitBase(f, to, a), other = emitGEP(f, to, base, last, a.step);
    if (a.step < 0)
      std::swap(base, other);
    return ranges[group] = {emitGEP(f, to, base, getInt(f, min)), emitGEP(f, to, other, getInt(f, max))};
  };
  ranges.assign(temp, accesses.size(), {OpId::None, OpId::None});
  OpId fails = OpId::None;
  auto add_check = [&](OpId v) { fails = fails == OpId::None ? v : emit(f, to, Opcode::Or, fails, v); };
  for (OpId v : steps) {
    // The first iteration does not need it, so it may be poison.
    const OpId step = emit(f, to, Opcode::Freeze, f[v].type, 0, {v});
    add_check(emit(f, to, Pred::NE, step, getInt(f, f[v].type, 1)));
  }
  for (Check c : checks) {
    if (int64_t low, high; findDistances(f, c, low, high)) {
      auto address = [&](uint32_t group) {
        return emit(f, to, Opcode::PtrToInt, int64_type, 0, {emitBase(f, to, accesses[group])});
      };
      const OpId b_address = address(c.b), a_address = address(c.a);
      const OpId distance = emit(f, to, Opcode::Sub, b_address, a_address);
      const OpId above_low = emit(f, to, Opcode::Sub, distance, getInt(f, low));
      add_check(emit(f, to, Pred::ULT, above_low, getInt(f, high - low + 1)));
      continue;
    }
    Range x = get_range(c.a), y = get_range(c.b);
    OpId before = emit(f, to, Pred::ULT, x.begin, y.end), after = emit(f, to, Pred::ULT, y.begin, x.end);
    add_check(emit(f, to, Opcode::And, before, after));
  }
  return fails;
}

// A vector of copies of `v`, which does not change in the loop.
OpId LoopVectorize::getSplat(Func &f, OpId v) {
  for (Splat s : splats)
    if (s.value == v)
      return s.vector;
  TypeId type = m.getVectorType(f[v].type, width);
  OpId s;
  if (f[v].opc == Opcode::ConstInt || f[v].opc == Opcode::ConstFP) {
    s = f.getConst(Opcode::ConstSplat, type, f.constBits(v));
  } else {
    OpId poison = f.getConst(Opcode::ConstPoison, type, 0);
    s = emit(f, vector_preheader, Opcode::InsertElement, type, 0, {poison, v, getInt(f, 0)});
    mask.assign(temp, width, 0);
    s = emit(f, vector_preheader, Opcode::ShuffleVector, type, width, {s, poison}, f.addWords(mask));
  }
  splats.push(temp, {v, s});
  return s;
}

// Part `part` of `v` as a vector.
OpId LoopVectorize::getVector(Func &f, OpId v, uint32_t part) {
  return isInLoop(f, v) ? vectors[index_of[v] * parts + part] : getSplat(f, v);
}

// The value of `v` in the first lane.
OpId LoopVectorize::getScalar(const Func &f, OpId v) const { return isInLoop(f, v) ? scalars[index_of[v]] : v; }

// Vectors of an induction for `op`, which has the values of `phi`, perhaps in
// fewer bits.
void LoopVectorize::widenInduction(Func &f, OpId op, const Induction &x) {
  TypeId element = f[op].type, type = m.getVectorType(element, width);
  auto get = [&](uint64_t v) { return getInt(f, element, v); };
  OpId start = x.start;
  if (f[start].type != element)
    start = emit(f, vector_preheader, Opcode::Trunc, element, 0, {start});
  OpId steps = f.getConst(Opcode::ConstPoison, type, 0);
  for (uint32_t i = 0; i != width; ++i)
    steps = emit(f, vector_preheader, Opcode::InsertElement, type, 0, {steps, get(i * x.step), getInt(f, i)});
  OpId first = emit(f, vector_preheader, Opcode::Add, getSplat(f, start), steps);
  OpId phi = f.insertPhi(f.first(vector_body), type, 0, 2, loc);
  f.initOperand(phi, 0, first);
  for (uint32_t p = 0; p != parts; ++p)
    vectors[index_of[op] * parts + p] =
        p ? emit(f, vector_body, Opcode::Add, phi, getSplat(f, get(p * width * x.step))) : phi;
  f.initOperand(phi, 1, emit(f, vector_body, Opcode::Add, phi, getSplat(f, get(width * parts * x.step))));
}

// Loads or stores the parts of `op`.
void LoopVectorize::widenAccess(Func &f, OpId op, uint32_t i) {
  const Op def = f[op];
  bool is_store = def.opc == Opcode::Store;
  const Access *a = accesses.begin();
  while (a->op != op)
    ++a;
  OpId address = getScalar(f, f.operand(op, is_store));
  if (!a->step) {
    OpId load = emit(f, vector_preheader, Opcode::Load, def.type, def.flags, {address}, def.extra);
    for (uint32_t p = 0; p != parts; ++p)
      vectors[i * parts + p] = getSplat(f, load);
    return;
  }
  TypeId element = is_store ? f[f.operand(op, 0)].type : def.type, type = m.getVectorType(element, width);
  if (a->step != int64_t(a->size) && a->step != -int64_t(a->size)) {
    for (uint32_t p = 0; p != parts; ++p) {
      OpId v = is_store ? getVector(f, f.operand(op, 0), p) : f.getConst(Opcode::ConstPoison, type, 0);
      for (uint32_t j = 0; j != width; ++j) {
        OpId at = emitGEP(f, vector_body, address, getInt(f, a->step * (p * width + j)));
        if (is_store) {
          OpId x = emit(f, vector_body, Opcode::ExtractElement, element, 0, {v, getInt(f, j)});
          emit(f, vector_body, Opcode::Store, f.void_type, def.flags, {x, at}, def.extra);
        } else {
          OpId x = emit(f, vector_body, Opcode::Load, element, def.flags, {at}, def.extra);
          v = emit(f, vector_body, Opcode::InsertElement, type, 0, {v, x, getInt(f, j)});
        }
      }
      vectors[i * parts + p] = v;
    }
    return;
  }
  auto reverse = [&](OpId v) {
    mask.clear();
    for (uint32_t j = width; j--;)
      mask.push(temp, j);
    return emit(f, vector_body, Opcode::ShuffleVector, type, width, {v, f.getConst(Opcode::ConstPoison, type, 0)},
                f.addWords(mask));
  };
  unsigned flags = f[address].opc == Opcode::GEP ? f[address].flags & (InBounds | NSW) : 0;
  for (uint32_t p = 0; p != parts; ++p) {
    int64_t offset = a->step > 0 ? int64_t(p * width) : -int64_t(p * width + width - 1);
    OpId at = emit(f, vector_body, Opcode::GEP, f[address].type, flags, {address, getInt(f, offset)}, a->size);
    if (is_store) {
      OpId v = getVector(f, f.operand(op, 0), p);
      emit(f, vector_body, Opcode::Store, f.void_type, def.flags, {a->step > 0 ? v : reverse(v), at}, def.extra);
    } else {
      OpId v = emit(f, vector_body, Opcode::Load, type, def.flags, {at}, def.extra);
      vectors[i * parts + p] = a->step > 0 ? v : reverse(v);
    }
  }
}

void LoopVectorize::widen(Func &f, uint32_t i) {
  OpId op = body[i];
  const Op def = f[op];
  if (isAccess(def))
    return widenAccess(f, op, i);
  if (def.opc == Opcode::Trunc && isInLoop(f, f.operand(op, 0)))
    if (const Induction *x = inductionOf(f.operand(op, 0)))
      return widenInduction(f, op, *x);
  TypeId type = m.getVectorType(def.type, width);
  for (uint32_t p = 0; p != parts; ++p) {
    OpId operands[3];
    uint32_t count = std::min(def.numOperands(), 3u);
    for (uint32_t j = 0; j != count; ++j) {
      OpId v = f.operand(op, j);
      bool is_condition = def.opc == Opcode::Select && !j && !isInLoop(f, v);
      operands[j] = is_condition ? v : getVector(f, v, p);
    }
    // The scalar loop forgets a poison condition if a later one is true.
    if (std::ranges::any_of(reductions, [&](const Reduction &r) { return r.is_last && r.next == op; }))
      operands[0] = emit(f, vector_body, Opcode::Freeze, f[operands[0]].type, 0, {operands[0]});
    OpId v;
    if (def.opc == Opcode::Call && m.calls[def.extra].kind == Intrinsic::FAbs) {
      const uint32_t bits = m.types[def.type].bits;
      const TypeId ints = m.getVectorType(m.getIntType(bits), width);
      v = emit(f, vector_body, Opcode::BitCast, ints, 0, {operands[0]});
      v = emit(f, vector_body, Opcode::And, v, f.getConst(Opcode::ConstSplat, ints, lowBits(bits - 1)));
      v = emit(f, vector_body, Opcode::BitCast, type, 0, {v});
    } else if (def.opc == Opcode::Call) {
      v = emit(f, vector_body, Opcode::FAdd, emit(f, vector_body, Opcode::FMul, operands[0], operands[1]), operands[2]);
    } else {
      const unsigned flags = is_reduced[i] && m.types[def.type].kind == TypeKind::Int ? 0 : def.flags;
      v = append(f, vector_body, def.opc, type, flags, {operands, count}, def.extra);
    }
    vectors[i * parts + p] = v;
  }
}

// Runs the ops of `r` for one lane after the other. Returns the last value.
OpId LoopVectorize::reduceInOrder(Func &f, const Reduction &r) {
  OpId result = getScalar(f, r.phi);
  Vec<OpId> operands;
  for (uint32_t p = 0; p != parts; ++p) {
    operands.clear();
    OpId before = r.phi;
    for (OpId op : chain.slice(r.first_op, r.num_ops)) {
      OpId x = f.operand(op, 0), y = f.operand(op, 1);
      operands.push(temp, f[op].opc == Opcode::Call
                              ? emit(f, vector_body, Opcode::FMul, getVector(f, x, p), getVector(f, y, p))
                              : getVector(f, x == before ? y : x, p));
      before = op;
    }
    for (uint32_t lane = 0; lane != width; ++lane) {
      before = r.phi;
      for (uint32_t i = 0; i != r.num_ops; ++i) {
        OpId op = chain[r.first_op + i];
        const Op def = f[op];
        OpId x = emit(f, vector_body, Opcode::ExtractElement, def.type, 0, {operands[i], getInt(f, lane)});
        if (def.opc == Opcode::Call)
          result = emit(f, vector_body, Opcode::FAdd, x, result);
        else if (f.operand(op, 0) == before)
          result = emit(f, vector_body, def.opc, def.type, def.flags, {result, x});
        else
          result = emit(f, vector_body, def.opc, def.type, def.flags, {x, result});
        before = op;
      }
    }
  }
  return result;
}

// Joins the parts and the lanes of `r`.
OpId LoopVectorize::reduce(Func &f, const Reduction &r) {
  if (r.join == Opcode::Dead)
    return f.operand(getScalar(f, r.phi), 1);
  OpId v = getVector(f, r.next, 0);
  TypeId type = f[v].type;
  const Op next = f[r.next];
  unsigned flags = m.types[next.type].kind != TypeKind::Float ? 0 : next.opc == Opcode::Select ? 1 : next.flags;
  auto join = [&](OpId x, OpId y) {
    if (r.join != Opcode::Select)
      return emit(f, middle, r.join, type, flags, {x, y});
    OpId keeps;
    if (m.types[next.type].kind == TypeKind::Float)
      keeps = emit(f, middle, Opcode::FCmp, m.getVectorType(m.getIntType(1), width),
                   (r.keeps == Pred::SGT ? OGT : OLT) << PredShift, {x, y});
    else
      keeps = emit(f, middle, r.keeps, x, y);
    return emit(f, middle, Opcode::Select, type, 0, {keeps, x, y});
  };
  for (uint32_t p = 1; p != parts; ++p)
    v = join(v, getVector(f, r.next, p));
  for (uint32_t half = width / 2; half; half /= 2) {
    mask.clear();
    for (uint32_t i = 0; i != width; ++i)
      mask.push(temp, i < half ? half + i : ~0u);
    OpId high = emit(f, middle, Opcode::ShuffleVector, type, width, {v, f.getConst(Opcode::ConstPoison, type, 0)},
                     f.addWords(mask));
    v = join(v, high);
  }
  return emit(f, middle, Opcode::ExtractElement, f[r.next].type, 0, {v, getInt(f, 0)});
}

// `start` after `count` steps of `step`.
OpId LoopVectorize::emitSteps(Func &f, BlockId to, OpId start, int64_t step, OpId count) {
  TypeId type = f[start].type;
  if (m.types[type].kind == TypeKind::Ptr)
    return emitGEP(f, to, start, count, step);
  if (type != int64_type)
    count = emit(f, to, Opcode::Trunc, type, 0, {count});
  return emit(f, to, Opcode::Add, start, emit(f, to, Opcode::Mul, count, getInt(f, type, step)));
}

// Finds the ops of the loop. Returns false if there are too many.
bool LoopVectorize::collect(const Func &f) {
  body.clear();
  for (OpId op : f.ops(b))
    if (op != f.last(b)) {
      index_of[op] = body.size();
      body.push(temp, op);
    }
  return body.size() <= max_size;
}

// Finds what the loop accesses. Returns false if it is too much, or some writes are
// not known. A load may be missing.
bool LoopVectorize::findAccesses(const Func &f) {
  terms.clear();
  symbols.clear();
  accesses.clear();
  for (OpId op : body) {
    const Op &def = f[op];
    if (isAccess(def)
            ? def.flags & Volatile || (!addAccess(f, op) && def.opc == Opcode::Store) || accesses.size() > max_accesses
            : def.opc == Opcode::Call && !m.calls[def.extra].speculatable)
      return false;
  }
  return true;
}

// Whether the last iteration, which exists, gives all that the loop does.
bool LoopVectorize::onlyCounts(const Func &f) const {
  const Pred p = counter.pred;
  const uint32_t flags = f[counter.next].flags;
  // Up to the greatest number, the loop would not end.
  if (((p == Pred::ULE || p == Pred::UGE) && !(flags & NUW)) || ((p == Pred::SLE || p == Pred::SGE) && !(flags & NSW)))
    return false;
  return reductions.empty() && steps.empty() &&
         std::ranges::all_of(body, [&](OpId op) { return f[op].opc == Opcode::Phi || isRemovable(m, f[op]); });
}

// The predecessor that enters the loop, which goes nowhere else. Its branch is
// erased.
BlockId LoopVectorize::openPreheader(Func &f) {
  BlockId p = f.preds(b)[entry];
  if (f.numSuccs(p) != 1) {
    p = f.splitPreds(b, [&](uint32_t i) { return i == entry; });
    entry = f.preds(b)[0] == b;
  }
  f.erase(f.last(p));
  return p;
}

// Lets only the last iteration run.
void LoopVectorize::removeLoop(Func &f) {
  const BlockId p = openPreheader(f);
  const OpId last = emitLast(f, p);
  for (const Induction &x : inductions)
    f.setOperand(x.phi, entry, emitSteps(f, p, x.start, x.step, last));
  f.appendBr(p, loc);
  const uint32_t way_out = f.succs(b)[0] == b;
  f.keepSuccs(b, {&way_out, 1});
  f.erase(f.last(b));
  f.appendBr(b, loc);
}

// Whether the loop of `b` can run in vectors at all.
bool LoopVectorize::analyze(const Func &f) {
  uint32_t num_accesses = 0;
  for (OpId op : body) {
    if (f[op].opc == Opcode::Alloca || (isAccess(f[op]) && !canWiden(f, op)))
      return false;
    num_accesses += isAccess(f[op]);
  }
  if (num_accesses != accesses.size() || !checkDependences(f) || !markNeeds(f))
    return false;
  // The address of a load that does not change is computed before the loop.
  for (const Access &a : accesses)
    if (!a.step && isInLoop(f, f.operand(a.op, 0)))
      return false;
  is_reduced.assign(temp, body.size(), false);
  for (OpId v : chain)
    is_reduced[index_of[v]] = true;
  return std::ranges::any_of(needs, [](uint8_t n) { return n & Vector; });
}

// Predictive commoning: keeps what an iteration stores in a register if later ones
// load it. Loads that wait for a store are slow, but others are as cheap as moving
// a value from one register to the next.
bool LoopVectorize::reuseAccesses(Func &f) {
  if (!steps.empty())
    return false;
  BlockId p = BlockId::None;
  for (uint32_t i = 0; i != accesses.size(); ++i) {
    const Access a = accesses[i];
    const Op def = f[a.op];
    if (def.opc != Opcode::Load || !a.step)
      continue;
    // Whether `x`, `n` iterations before `a`, may write to the address of `a`.
    auto may_write = [&](const Access &x, unsigned n) {
      if (f[x.op].opc != Opcode::Store)
        return false;
      if (x.group != a.group)
        return aa.mayAlias(aa.getRef(x.object, 0, f[x.op].extra), aa.getRef(a.object, 0, def.extra));
      const int64_t distance = x.offset - n * a.step - a.offset;
      return distance > -int64_t(x.size) && distance < int64_t(a.size);
    };
    // The last op of the iteration before that stores to the address, or a load of
    // what an earlier one stored, unless an op after it may write there.
    uint32_t j = accesses.size();
    auto is_same = [&](const Access &x) {
      return x.group == a.group && x.offset - a.step == a.offset && accessedType(f, x.op) == def.type &&
             f[x.op].opc != Opcode::Load;
    };
    while (j && !is_same(accesses[j - 1]) && !may_write(accesses[j - 1], 1))
      --j;
    if (!j || !is_same(accesses[j - 1]) ||
        std::any_of(accesses.begin(), accesses.begin() + i, [&](const Access &x) { return may_write(x, 0); }))
      continue;

    if (p == BlockId::None)
      p = openPreheader(f);
    const OpId from = accesses[j - 1].op, value = f[from].opc == Opcode::Store ? f.operand(from, 0) : from;
    const OpId address = emitGEP(f, p, emitBase(f, p, a), getInt(f, a.offset));
    const OpId phi = f.insertPhi(f.first(b), def.type, 0, 2, loc);
    f.initOperand(phi, entry, emit(f, p, Opcode::Load, def.type, def.flags, {address}, def.extra));
    f.initOperand(phi, !entry, value);
    f.replaceAllUses(a.op, phi);
    f.erase(a.op);
    accesses[i].op = phi;
  }
  if (p == BlockId::None)
    return false;
  f.appendBr(p, loc);
  return true;
}

// Makes the phis of `r` in the vector loop, before `index`.
void LoopVectorize::startReduction(Func &f, const Reduction &r, OpId index) {
  const TypeId element = f[r.phi].type, type = m.getVectorType(element, width);
  const uint32_t i = index_of[r.phi], bits = m.types[element].bits;
  if (r.join == Opcode::Dead) {
    scalars[i] = f.insertPhi(index, element, 0, 2, loc);
    f.initOperand(scalars[i], 0, r.start);
    return;
  }
  uint64_t neutral = r.join == Opcode::Mul    ? 1
                     : r.join == Opcode::And  ? lowBits(bits)
                     : r.join == Opcode::FAdd ? 1ull << (bits - 1)
                     : r.join == Opcode::FMul ? (bits == 32 ? 0x3f800000 : 0x3ff0000000000000)
                                              : 0;
  // A minimum may start from the same value in each lane.
  OpId neutrals = r.join == Opcode::Select ? getSplat(f, r.start) : f.getConst(Opcode::ConstSplat, type, neutral);
  for (uint32_t part = 0; part != parts; ++part) {
    OpId phi = vectors[i * parts + part] = f.insertPhi(index, type, 0, 2, loc);
    f.initOperand(phi, 0,
                  part || r.join == Opcode::Select
                      ? neutrals
                      : emit(f, vector_preheader, Opcode::InsertElement, type, 0, {neutrals, r.start, getInt(f, 0)}));
  }
}

void LoopVectorize::vectorize(Func &f, BlockId p, OpId count, uint64_t known_count) {
  const uint32_t lanes = width * parts;
  auto branch = [&](BlockId from, OpId cond, BlockId if_true, BlockId if_false) {
    append(f, from, Opcode::CondBr, f.void_type, 0, {&cond, 1});
    f.setSuccs(from, {if_true, if_false});
  };

  // The exit gets no other predecessors, and a phi for each value of the loop.
  const uint32_t way_out = f.succs(b)[0] == b;
  BlockId exit = f.succs(b)[way_out];
  if (f.numPreds(exit) != 1)
    exit = f.splitPreds(exit, [&, at = f.predIndex(b, way_out)](uint32_t i) { return i == at; });
  for (OpId op : live_outs)
    readThroughPhi(f, op, exit, [&](UseRef u) { return !isInLoop(f, u.user) && !f.isPhiOf(u.user, exit); });

  const bool has_rest = !known_count || known_count % lanes, has_checks = checks.size() + steps.size();
  vector_preheader = f.addBlock();
  vector_body = f.addBlock();
  middle = f.addBlock();
  const bool may_rerun = std::ranges::any_of(reductions, &Reduction::has_unknown_zero);
  // The preheader of the scalar loop.
  const BlockId rest = has_rest || has_checks || may_rerun ? f.addBlock() : BlockId::None;
  Vec<Edge> skips;
  auto skip_if = [&](OpId cond, BlockId next) {
    branch(p, cond, rest, next);
    skips.push(temp, {p, 0});
    f.setPreds(next, {{p, 1}});
    p = next;
  };
  if (!known_count)
    skip_if(emit(f, p, Pred::ULT, count, getInt(f, min_count)), has_checks ? f.addBlock() : vector_preheader);
  if (has_checks) {
    skip_if(emitChecks(f, p, count), vector_preheader);
  } else if (known_count) {
    f.appendBr(p, loc, vector_preheader);
    f.setPreds(vector_preheader, {{p, 0}});
  }

  OpId done = emit(f, vector_preheader, Opcode::And, count, getInt(f, -uint64_t(lanes)));
  splats.clear();
  vectors.assign(temp, body.size() * parts, OpId::None);
  scalars.assign(temp, body.size(), OpId::None);
  // Its own counter, which other phis precede.
  OpId index = f.createPhi(int64_type, 0, 2);
  f.append(vector_body, index);
  f.initOperand(index, 0, getInt(f, 0));
  const OpId last = f.last(b);
  for (uint32_t i = 0; i != body.size(); ++i) {
    OpId op = body[i];
    loc = f.attachments[op].loc;
    const Induction *x = f[op].opc == Opcode::Phi ? inductionOf(op) : nullptr;
    if (needs[i] & Scalar) {
      if (x) {
        OpId phi = scalars[i] = f.insertPhi(index, f[op].type, 0, 2, loc);
        f.initOperand(phi, 0, x->start);
        f.initOperand(phi, 1, emitSteps(f, vector_body, phi, x->step, getInt(f, lanes)));
      } else {
        const Op def = f[op];
        Vec<OpId> operands;
        for (OpId v : f.operands(op))
          operands.push(temp, getScalar(f, v));
        scalars[i] = append(f, vector_body, def.opc, def.type, def.flags, operands, def.extra);
      }
    }
    if (x && needs[i] & Vector) {
      widenInduction(f, op, *x);
    } else if (f[op].opc == Opcode::Phi && !x) {
      const Reduction *r = reductions.begin();
      while (r->phi != op)
        ++r;
      startReduction(f, *r, index);
    } else if (f[op].opc != Opcode::Phi && needs[i] & Vector) {
      widen(f, i);
    }
  }
  for (const Reduction &r : reductions) {
    loc = f.attachments[r.next].loc;
    if (r.join == Opcode::Dead)
      f.initOperand(getScalar(f, r.phi), 1, reduceInOrder(f, r));
    else
      for (uint32_t part = 0; part != parts; ++part)
        f.initOperand(getVector(f, r.phi, part), 1, getVector(f, r.next, part));
  }

  loc = f.attachments[last].loc;
  f.appendBr(vector_preheader, loc, vector_body);
  OpId next = emit(f, vector_body, Opcode::Add, int64_type, NUW, {index, getInt(f, lanes)});
  f.initOperand(index, 1, next);
  OpId is_done = emit(f, vector_body, Pred::EQ, next, done);
  branch(vector_body, is_done, middle, vector_body);
  f.setPreds(vector_body, {{vector_preheader, 0}, {vector_body, 1}});
  f.setPreds(middle, {{vector_body, 0}});

  // The values after the vector loop.
  struct End {
    OpId phi, next, start, end;
  };
  Vec<End> ends;
  for (const Induction &x : inductions)
    ends.push(temp, {x.phi, x.next, x.start, emitSteps(f, middle, x.start, x.step, done)});
  for (const Reduction &r : reductions)
    ends.push(temp, {r.phi, r.next, r.start, reduce(f, r)});
  if (may_rerun) {
    OpId is_unknown = OpId::None;
    for (uint32_t i = 0; i != reductions.size(); ++i) {
      if (!reductions[i].has_unknown_zero)
        continue;
      const OpId end = ends[inductions.size() + i].end, zero = f.getConst(Opcode::ConstFP, f[end].type, 0);
      const OpId is_zero = emit(f, middle, Opcode::FCmp, m.getIntType(1), OEQ << PredShift, {end, zero});
      is_unknown = is_unknown == OpId::None ? is_zero : emit(f, middle, Opcode::Or, is_unknown, is_zero);
    }
    // The loop does not branch on the result, which may be poison.
    is_unknown = emit(f, middle, Opcode::Freeze, f[is_unknown].type, 0, {is_unknown});
    const BlockId next = f.addBlock();
    branch(middle, is_unknown, rest, next);
    f.setPreds(next, {{middle, 1}});
    skips.push(temp, {middle, 0});
    middle = next;
  }
  auto end_of = [&](OpId op) {
    if (!isInLoop(f, op))
      return op;
    for (const End &e : ends)
      if (e.next == op)
        return e.end;
    if (const Induction *x = inductionOf(op))
      return emitSteps(f, middle, x->start, x->step, emit(f, middle, Opcode::Add, done, getInt(f, ~0ull)));
    OpId v = getVector(f, op, parts - 1);
    return emit(f, middle, Opcode::ExtractElement, f[op].type, 0, {v, getInt(f, width - 1)});
  };
  if (has_rest && known_count) {
    f.appendBr(middle, loc, rest);
  } else {
    has_rest ? f.setSuccs(middle, {exit, rest}) : f.setSuccs(middle, {exit});
    f.addPred(exit, {middle, 0}, f.predIndex(b, way_out), end_of);
    if (has_rest)
      branch(middle, emit(f, middle, Pred::EQ, done, count), exit, rest);
    else
      f.appendBr(middle, loc);
  }

  // The rest starts where the vectors end.
  if (rest == BlockId::None) {
    f.removePred(b, entry);
    return;
  }
  f.appendBr(rest, loc, b);
  f.setPred(b, entry, {rest, 0});
  if (has_rest)
    skips.push(temp, {middle, !known_count});
  f.setPreds(rest, skips);
  for (const End &e : ends) {
    OpId value = f.insertPhi(f.first(rest), f[e.phi].type, 0, skips.size(), f.attachments[e.phi].loc);
    for (uint32_t s = 0; s != skips.size(); ++s)
      f.initOperand(value, s, has_rest && s + 1 == skips.size() ? e.end : e.start);
    f.setOperand(e.phi, entry, value);
  }
}

// Returns whether the function changed.
bool LoopVectorize::visit(Func &f) {
  if (f[f.last(b)].opc != Opcode::CondBr || f.numPreds(b) != 2 || (f.succs(b)[0] == b) == (f.succs(b)[1] == b))
    return false;
  if (m.loopFacts(f.attachments[f.last(b)].meta).is_scalar)
    return false;
  entry = f.preds(b)[0] == b;
  loc = f.attachments[f.last(b)].loc;
  if (!collect(f))
    return false;
  // The counter decides about the end.
  const bool has_counter = findPhis(f) && findCounter(f, m, b, b, counter, steps) && !isInLoop(f, counter.bound);
  if (has_counter && onlyCounts(f)) {
    removeLoop(f);
    return true;
  }
  if (!findAccesses(f))
    return false;
  if (!has_counter || !analyze(f) || (accesses.empty() && !steps.empty()))
    return reuseAccesses(f);

  // A constant number of iterations decides about the width.
  uint64_t known_count = 0;
  bool is_changed = false;
  if (f[counter.start].opc == Opcode::ConstInt && f[counter.bound].opc == Opcode::ConstInt) {
    BlockId scratch = f.addBlock();
    OpId count = emitCount(f, scratch);
    if (f[count].opc == Opcode::ConstInt)
      known_count = f.constBits(count);
    f.eraseBlock(scratch);
    is_changed = true;
    if (!known_count)
      return is_changed;
  }
  if (!chooseWidth(f, known_count))
    return reuseAccesses(f) || is_changed;

  const BlockId p = openPreheader(f);
  OpId count = known_count ? getInt(f, known_count) : emitCount(f, p);
  vectorize(f, p, count, known_count);
  ++stats.vectorized;
  return true;
}

// Makes block b a loop if it starts a chain of blocks that ends with a branch
// back. Returns whether it is one.
bool LoopVectorize::mergeBlocks(Func &f, bool &changed) {
  auto branches_back = [&](BlockId x) {
    BlockRange succs = f.succs(x);
    return contains(succs, b);
  };
  if (f.numPreds(b) != 2)
    return false;
  BlockId last = b;
  while (!branches_back(last)) {
    if (f.numSuccs(last) != 1)
      return false;
    last = f.succs(last)[0];
    if (f.numPreds(last) != 1 || f[f.first(last)].opc == Opcode::Phi)
      return false;
  }
  for (changed |= last != b; !branches_back(b);)
    f.mergeSuccessor(b);
  return true;
}

bool LoopVectorize::run(Func &f) {
  if (m.functions[f.index].no_vectorize)
    return false;
  bool changed = false;
  for (uint32_t i = 0, num_blocks = f.numBlocks(); i != num_blocks; ++i) {
    b = BlockId(i);
    if (!mergeBlocks(f, changed))
      continue;
    int64_type = m.getIntType(64);
    index_of.extend(temp, f.numOps() - std::min(f.numOps(), index_of.size()));
    aa.init(f);
    changed |= visit(f);
  }
  if (changed) {
    dt.of = nullptr;
    dt.require(f);
    f.removeDead(m);
  }
  return changed;
}
} // namespace miniopt
