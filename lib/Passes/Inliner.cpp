//===- Inliner.cpp - Replace calls by the body of the callee --------------===//
#include "Passes/Passes.h"
#include "Passes/Simplify.h"
#include <algorithm>
#include <climits>

namespace miniopt {
// Propagates block frequencies from the entry. The successors of a block are equally likely if the branch has no
// probability. Edges to blocks that end in unreachable or unwind count as never taken.
void Inliner::estimateFrequencies(Func &f) {
  li.require(f, dt);
  const uint32_t num = dt.rpo.size();
  is_dead_end.assign(temp, num, false);
  loop_edges.assign(temp, li.loops.size(), {0, 0});
  // The outermost loop that an edge leaves.
  auto left_loop = [&](uint32_t from, uint32_t to) {
    uint32_t left = LoopInfo::none;
    for (uint32_t i = li.loop_of[from]; i != LoopInfo::none && !li.contains(i, to); i = li.loops[i].parent)
      left = i;
    return left;
  };
  for (uint32_t i = num; i--;) {
    BlockId b = dt.rpo[i];
    BlockRange succs = f.succs(b);
    is_dead_end[i] =
        f[firstNonPhi(f, b)].opc == Opcode::LandingPad || f[f.last(b)].opc == Opcode::Unreachable ||
        (!succs.empty() && std::ranges::all_of(succs, [&](BlockId s) { return is_dead_end[dt.number[s]]; }));
    for (BlockId s : succs)
      if (uint32_t left = left_loop(i, dt.number[s]); left != LoopInfo::none && !is_dead_end[dt.number[s]])
        ++loop_edges[left].num_exits;
  }
  frequency.assign(temp, num, 0);
  frequency[0] = 1;
  for (uint32_t i = 0; i != num; ++i) {
    uint32_t loop = li.loop_of[i];
    if (loop != LoopInfo::none && li.loops[loop].header == i) {
      loop_edges[loop].entry = frequency[i];
      frequency[i] *= loop_iterations;
    }
    const Op &t = f[f.last(dt.rpo[i])];
    const uint32_t probability = t.opc == Opcode::CondBr ? t.extra : 0;
    BlockRange succs = f.succs(dt.rpo[i]);
    auto weight_of = [&](uint32_t j) {
      return !probability ? 1 : float(j ? invertProbability(probability) : probability) / certain;
    };
    float inside = 0;
    for (uint32_t j = 0; j != succs.size(); ++j)
      if (const uint32_t to = dt.number[succs[j]]; !is_dead_end[to] && left_loop(i, to) == LoopInfo::none)
        inside += weight_of(j);
    for (uint32_t j = 0; j != succs.size(); ++j) {
      const uint32_t to = dt.number[succs[j]];
      if (to <= i || is_dead_end[to])
        continue;
      if (uint32_t left = left_loop(i, to); left != LoopInfo::none)
        frequency[to] += loop_edges[left].entry / loop_edges[left].num_exits;
      else
        frequency[to] += frequency[i] * weight_of(j) / inside;
    }
  }
}

// Estimates the size of the code for `op`.
int Inliner::costOf(const Func &f, OpId op) const {
  const Op &def = f[op];
  switch (def.opc) {
  case Opcode::Phi:
  case Opcode::Alloca:
  case Opcode::Ret:
  case Opcode::Br:
  case Opcode::Unreachable:
  case Opcode::Resume:
  case Opcode::LandingPad:
  case Opcode::ExtractValue:
  case Opcode::Freeze:
  case Opcode::Trunc:
  case Opcode::BitCast:
  case Opcode::PtrToInt:
  case Opcode::PtrToAddr:
  case Opcode::IntToPtr:
    return 0;
  case Opcode::ZExt:
    return m.types[def.type].bits == 64 && m.types[f[f.operand(op, 0)].type].bits == 32 ? 0 : inst_cost;
  case Opcode::GEP:
    // Part of the addresses that use it.
    return isConstant(f[f.operand(op, 1)].opc) || def.extra == 1 || def.extra == 2 || def.extra == 4 || def.extra == 8
               ? 0
               : inst_cost;
  case Opcode::Switch: {
    const int cases = def.numOperands() - 1, compares = cases <= 3 ? cases : cases * 3 / 2 - 1;
    // The second number is for a jump table.
    return 2 * inst_cost * (m.functions[f.index].no_jump_tables ? compares : std::min(compares, cases / 2 + 2));
  }
  case Opcode::Call:
  case Opcode::Invoke: {
    const CallInfo &info = m.calls[def.extra];
    if (isLifetimeMarker(info.kind))
      return 0;
    if (info.is_intrinsic)
      return inst_cost;
    // LLVM's: an indirect call has no penalty.
    return inst_cost * int(def.numOperands()) + (isConstant(f[f.operands(op).back()].opc) ? call_penalty : 0);
  }
  default:
    return inst_cost;
  }
}

// The cost of the ops that go away with the only edge to `b`.
int Inliner::costBelow(const Func &f, BlockId b) const {
  uint32_t n = dt.number[b];
  return f.numPreds(b) == 1 ? costs_before[dt.leave[n]] - costs_before[dt.enter[n]] : 0;
}

// Uses costs_before of the same function.
InlineSummary::Saving Inliner::savingOf(const Func &f, OpId arg) {
  InlineSummary::Saving s = {0, 0, false};
  if (m.types[f[arg].type].kind == TypeKind::Ptr) {
    // The accesses to a slot go away if its address is used for nothing else.
    worklist.clear();
    worklist.push(temp, arg);
    while (!worklist.empty() && s.if_slot >= 0)
      for (UseRef u : f.uses(worklist.pop())) {
        const Op &user = f[u.user];
        bool is_access = user.opc == Opcode::Load || (user.opc == Opcode::Store && u.n == 1);
        if (user.opc == Opcode::GEP && f[f.operand(u.user, 1)].opc == Opcode::ConstInt)
          worklist.push(temp, u.user);
        else if (is_access && !(user.flags & Volatile))
          s.if_slot += inst_cost;
        else if (user.opc != Opcode::Call || !m.calls[user.extra].is_intrinsic) {
          s.if_slot = -1;
          break;
        }
      }
    s.if_slot = std::max(s.if_slot, 0);
  }

  // The ops with only constant operands go away.
  ++mark;
  auto is_known = [&](OpId v) { return isConstant(f[v].opc) || marks[v] == mark; };
  marks[arg] = mark;
  worklist.clear();
  worklist.push(temp, arg);
  while (!worklist.empty()) {
    OpId v = worklist.pop();
    for (UseRef u : f.uses(v)) {
      const Op &user = f[u.user];
      if (marks[u.user] == mark)
        continue;
      if (isArithmetic(user.opc)) {
        OperandRange ops = f.operands(u.user);
        if (!std::ranges::all_of(ops, is_known))
          continue;
        marks[u.user] = mark;
        s.has_folds = true;
        s.if_constant += costOf(f, u.user);
        worklist.push(temp, u.user);
      } else if (isCall(user.opc)) {
        if (u.n + 1 == user.numOperands())
          s.if_constant += indirect_call_bonus;
      } else if ((user.opc == Opcode::CondBr || user.opc == Opcode::Switch) && !u.n) {
        marks[u.user] = mark;
        s.has_folds = true;
        s.if_constant += costOf(f, u.user);
        // The successor that costs least stays.
        int size = 0, kept = INT_MAX;
        for (BlockId b : f.succs(user.block)) {
          size += costBelow(f, b);
          kept = std::min(kept, costBelow(f, b));
        }
        s.if_constant += size - kept;
      }
    }
  }
  return s;
}

// Returns whether `is_final` is true for each function that `call` passes.
template <class Fn> bool Inliner::allArguments(const Func &f, OpId call, Fn is_final) const {
  OperandRange operands = f.operands(call);
  return std::ranges::all_of(operands.first(operands.size() - 1), [&](OpId v) {
    const uint32_t function = f[v].opc == Opcode::ConstSymbol ? m.symbols[f[v].extra].function : none;
    return function == none || is_final(function);
  });
}

void Inliner::summarize(Func &g) {
  const uint32_t function = graph.indexOf(g);
  if (!m.functions[function].num_calls || m.functions[function].no_inline)
    return;
  // Inlining copies the records of `g` to each call site, so erase useless ones first.
  if (g.hasRecords())
    g.eraseUnknownVariables(temp);
  InlineSummary &s = graph.summaries[function];
  estimateFrequencies(g);
  s.blocks.append(dt.rpo);
  sites.clear();
  costs_before.assign(temp, dt.rpo.size() + 1, 0);
  uint32_t num_ops = 0, num_vectors = 0;
  worklist.clear();
  for (uint32_t i = 0; i != dt.rpo.size(); ++i) {
    BlockId b = dt.rpo[i];
    int &cost = costs_before[dt.enter[i] + 1];
    s.num_returns += g[g.last(b)].opc == Opcode::Ret;
    for (OpId op : g.ops(b)) {
      const Op &def = g[op];
      cost += costOf(g, op);
      ++num_ops;
      num_vectors += def.opc == Opcode::ExtractElement || m.types[def.type].kind == TypeKind::Vector;
      if (def.opc == Opcode::Alloca) {
        s.is_fixed |= def.numOperands() || b != BlockId(0);
        s.stack_size += m.types[TypeId(def.extra)].size;
      }
      if (!isCall(def.opc))
        continue;
      const CallInfo &info = m.calls[def.extra];
      if (info.kind == Intrinsic::IsConstant)
        worklist.push(temp, op);
      // A copy of one level of a recursion gains little, and hides the call.
      s.is_fixed |= info.is_pinned || calleeOf(g, m, op) == function;
      if (def.flags & CalleeIsFinal || g[g.operands(op).back()].opc == Opcode::Arg)
        sites.push(temp, {op, frequency[i], none, allArguments(g, op, [](uint32_t) { return false; })});
    }
  }
  for (uint32_t i = 0; i != dt.rpo.size(); ++i)
    costs_before[i + 1] += costs_before[i];
  s.cost = costs_before.back();
  // Like LLVM, count llvm.is.constant as false. It is true only if the argument is a constant after inlining.
  for (OpId op : worklist)
    for (UseRef u : g.uses(op))
      if (g[u.user].opc == Opcode::CondBr)
        s.cost -= 2 * inst_cost + costBelow(g, g.succs(g[u.user].block)[0]);
  s.sites.append(sites);
  s.bonus_percent = (s.blocks.size() == 1 ? 50 : 0) + (num_vectors <= num_ops / 10  ? 0
                                                       : num_vectors <= num_ops / 2 ? 75
                                                                                    : 150);
  marks.assign(temp, g.numOps(), 0);
  mark = 0;
  for (uint32_t i = 0; i != g.num_args; ++i) {
    s.savings.push(savingOf(g, OpId(i)));
    if (g[OpId(i)].flags & ByVal) {
      const uint32_t size = g.dereferenceable(OpId(i));
      s.is_fixed |= m.memcpy_symbol == none || !size || size == UINT32_MAX;
      s.stack_size += size;
    }
  }
}

// Finds what `g` does with the constant operands of `call`. Returns false once
// `cost` and that of the ops that stay reach `limit`.
bool Inliner::evaluate(const Func &f, OpId call, const Func &g, const InlineSummary &s, const int cost_before,
                       int limit, bool decides_branches) {
  int cost = cost_before;
  scratch.setArena(arena);
  scratch.clear();
  known.assign(temp, g.numOps(), OpId::None);
  is_reached.assign(temp, g.numBlocks(), false);
  is_visited.assign(temp, g.numBlocks(), false);
  taken.assign(temp, g.numBlocks(), BlockId::None);
  for (uint32_t i = 0; i != g.num_args; ++i)
    if (OpId v = f.operand(call, i); isConstant(f[v].opc) && !(g[OpId(i)].flags & ByVal))
      known[OpId(i)] = scratch.getConst(f[v].opc, f[v].type, f.constBits(v), f[v].flags);
  auto value_of = [&](OpId v) {
    if (isConstant(g[v].opc) && known[v] == OpId::None)
      known[v] = scratch.getConst(g[v].opc, g[v].type, g.constBits(v), g[v].flags);
    return known[v];
  };

  is_reached[BlockId(0)] = true;
  for (BlockId b : s.blocks) {
    is_visited[b] = true;
    if (!is_reached[b])
      continue;
    for (OpId op : g.ops(b)) {
      const Op &def = g[op];
      if (def.opc == Opcode::Phi) {
        // The same constant from each predecessor that runs, if all came before.
        OpId v = OpId::None;
        for (uint32_t i = 0; i != def.numOperands(); ++i) {
          BlockId p = g.preds(b)[i];
          if (is_visited[p] && (!is_reached[p] || (taken[p] != BlockId::None && taken[p] != b)))
            continue;
          OpId in = is_visited[p] ? value_of(g.operand(op, i)) : OpId::None;
          if (in == OpId::None || (v != OpId::None && in != v)) {
            v = OpId::None;
            break;
          }
          v = in;
        }
        known[op] = v;
        continue;
      }
      if (isArithmetic(def.opc) || def.opc == Opcode::CondBr || def.opc == Opcode::Switch) {
        operands.clear();
        for (OpId v : g.operands(op))
          if (OpId k = value_of(v); k != OpId::None)
            operands.push(temp, k);
          else
            break;
        if (isTerminator(def.opc)) {
          if (decides_branches && !operands.empty() && scratch[operands[0]].opc == Opcode::ConstInt) {
            uint32_t n = def.numOperands();
            if (def.opc == Opcode::CondBr)
              n = !scratch.constBits(operands[0]);
            else
              while (--n && value_of(g.operand(op, n)) != operands[0])
                ;
            taken[b] = g.succs(b)[n];
            continue;
          }
        } else if (operands.size() == def.numOperands() && !hasWords(def.opc)) {
          OpId folded = scratch.create(def.opc, def.type, def.flags, operands, def.extra);
          OpId v = simplify(scratch, m, folded);
          if (v != OpId::None && isConstant(scratch[v].opc)) {
            known[op] = v;
            continue;
          }
        }
      }
      cost += costOf(g, op);
      if (isCall(def.opc) && !isConstant(g[g.operands(op).back()].opc) && known[g.operands(op).back()] != OpId::None)
        cost -= indirect_call_bonus;
      if (cost >= limit)
        return false;
    }
    for (BlockId to : g.succs(b)) {
      if (taken[b] != BlockId::None && to != taken[b])
        continue;
      // Blocks after this one took it for dead. Only in an irreducible loop.
      if (is_visited[to] && !is_reached[to])
        return evaluate(f, call, g, s, cost_before, limit, false);
      is_reached[to] = true;
    }
  }
  return true;
}

bool Inliner::isWorthwhile(const Func &f, const Site &site, uint32_t callee, const InlineSummary &s) {
  const FunctionInfo &info = m.functions[callee];
  const Func &g = graph[callee];
  int limit = site.frequency < cold_frequency || info.is_cold ? cold_threshold
              : info.inline_hint                              ? hint_threshold
              : m.functions[f.index].optimizes_size           ? size_threshold
                                                              : threshold;
  limit += limit * int(s.bonus_percent) / 100;
  uint32_t num_args = f[site.call].numOperands() - 1;
  int saved = inst_cost * int(num_args + 1) + call_penalty, saved_at_most = 0;
  if (info.is_local && info.is_discardable && info.num_calls == 1 && site.history == none)
    saved += last_call_bonus;
  for (uint32_t i = 0; i != g.num_args; ++i) {
    OpId v = f.operand(site.call, i);
    const InlineSummary::Saving &saving = s.savings[i];
    // The call copies up to 8 words with a load and a store each.
    if (g[OpId(i)].flags & ByVal)
      saved += 2 * inst_cost * int(std::min((g.dereferenceable(OpId(i)) + 7ull) / 8, 8ull));
    if (isConstant(f[v].opc)) {
      saved_at_most += saving.if_constant;
      continue;
    }
    while (f[v].opc == Opcode::GEP && f[f.operand(v, 1)].opc == Opcode::ConstInt)
      v = f.operand(v, 0);
    if (f[v].opc == Opcode::Alloca)
      saved += saving.if_slot;
  }
  if (s.cost - saved < limit)
    return true;
  is_evaluated = s.cost - saved - saved_at_most < limit && evaluate(f, site.call, g, s, -saved, limit);
  return is_evaluated;
}

// The location of a copy of an op at `loc`.
uint32_t Inliner::copyLoc(Func &f, const Func &g, uint32_t loc) {
  if (!loc || !call_loc)
    return 0;
  if (last_loc.loc == loc)
    return last_loc.copy;
  const auto [base, call, other_loc] = g.getInlinedLoc(loc);
  // A copy of the callee has its own copies of the calls inlined there.
  if (call_copies[call + 1] == none) {
    const uint32_t outer = call == ~0u ? call_loc : copyLoc(f, g, g.inlined_calls[call]);
    call_copies[call + 1] = f.addInlinedCall(outer);
  }
  last_loc = {loc, f.addInlinedLoc({base, call_copies[call + 1], other_loc})};
  return last_loc.copy;
}

uint32_t Inliner::copyInstance(Func &f, const Func &g, uint32_t instance) {
  uint32_t &copy = instance_copies[instance];
  if (copy == none) {
    const VariableInstance &i = g.instance(instance);
    copy = f.addInstance({i.variable, copyLoc(f, g, i.loc), i.is_label});
  }
  return copy;
}

// Sets live_preds to the indices of the predecessors that go to `b`.
void Inliner::findLivePreds(const Func &g, BlockId b) {
  live_preds.clear();
  BlockRange preds = g.preds(b);
  for (uint32_t i = 0; i != preds.size(); ++i) {
    if (is_evaluated) {
      BlockId p = preds[i];
      if (!is_reached[p] || (taken[p] != BlockId::None && taken[p] != b))
        continue;
      // A switch may have several edges, but the branch in the copy has one.
      if (taken[p] == b && std::find(preds.begin(), preds.begin() + i, p) != preds.begin() + i)
        continue;
    }
    live_preds.push(temp, i);
  }
}

OpId Inliner::getCopy(Func &f, const Func &g, OpId v) {
  OpId &copy = copies[v];
  if (copy == OpId::None) {
    bool is_known = is_evaluated && known[v] != OpId::None;
    const Func &from = is_known ? scratch : g;
    OpId c = is_known ? known[v] : v;
    assert(isConstant(from[c].opc));
    copy = f.getConst(from[c].opc, from[c].type, from.constBits(c), from[c].flags);
  }
  return copy;
}

OpId Inliner::copyOp(Func &f, const Func &g, OpId op, Opcode opc) {
  const Op &def = g[op];
  uint32_t extra = def.extra;
  unsigned flags = def.flags;
  if (hasWords(opc))
    extra = f.addWords(g.words(op));
  else if (opc == Opcode::Call)
    flags &= ~Tail;
  operands.clear();
  for (OpId v : g.operands(op))
    operands.push(temp, getCopy(f, g, v));
  OpId copy = f.create(opc, def.type, flags, operands, extra);
  // Accesses of two copies may alias although their scopes say no.
  uint32_t meta = g.attachments[op].meta;
  if (meta < m.meta_without_scopes.size())
    meta = m.meta_without_scopes[meta];
  f.attachments[copy] = {copyLoc(f, g, g.attachments[op].loc), meta};
  copies[op] = copy;
  return copy;
}

// Gives `pad` only its phis, the LandingPad and a branch to the block that it
// returns, which has phis for these values.
BlockId Inliner::landingPadBody(Func &f, BlockId pad) {
  OpId lp = firstNonPhi(f, pad), after = f.next(lp);
  BlockId body;
  if (f[after].opc == Opcode::Br) {
    body = f.succs(pad)[0];
  } else {
    body = f.splitBlock(after);
    f.appendBr(pad, f.attachments[lp].loc, body);
    f.setPreds(body, {{pad, 0}});
  }
  for (OpId v = lp; v != OpId::None; v = f.prev(v))
    readThroughPhi(f, v, body, [&](UseRef u) { return !f.isPhiOf(u.user, body); });
  return body;
}

// Turns the ends of the blocks of resumes into branches to what `pad` does with
// an exception from its predecessor `edge`.
void Inliner::addResumes(Func &f, BlockId pad, uint32_t edge) {
  BlockId body = landingPadBody(f, pad);
  OpId lp = firstNonPhi(f, pad);
  uint32_t like = f.predIndex(pad, 0);
  for (const Return &r : resumes) {
    f.setSuccs(r.from, {body});
    f.addPred(body, {r.from, 0}, like, [&](OpId v) { return v == lp ? r.value : f.valueFrom(v, pad, edge); });
  }
}

// Copies the `size` bytes at `v` to a new slot before `call`.
OpId Inliner::copyByVal(Func &f, OpId call, OpId v, uint32_t size, unsigned align) {
  const TypeId ptr = f[v].type;
  OpId slot = f.insert(f.first(BlockId(0)), Opcode::Alloca, ptr, align, {}, uint32_t(m.getBytesType(size)));
  OpId callee = f.getConst(Opcode::ConstSymbol, ptr, uint64_t(m.memcpy_symbol) << 32);
  // The alignment of `v` is not known.
  f.insert(call, Opcode::Call, f.void_type, 0,
           {slot, v, getInt(f, m.getIntType(64), size), getInt(f, m.getIntType(1), 0), callee},
           m.getMemIntrinsic(Intrinsic::Memcpy, align, 0));
  return slot;
}

void Inliner::inlineCall(Func &f, const Site &site, uint32_t callee, const InlineSummary &s) {
  const Func &g = graph[callee];
  const OpId call = site.call;
  const bool is_invoke = f[call].opc == Opcode::Invoke;
  const BlockId at = f[call].block, entry = BlockId(0);
  copies.assign(temp, g.numOps(), OpId::None);
  copy_of.assign(temp, g.numBlocks(), BlockId::None);
  last_of.assign(temp, g.numBlocks(), BlockId::None);
  returns.clear();
  resumes.clear();
  call_loc = f.attachments[call].loc;
  last_loc = {0, 0};
  if (call_loc) {
    call_copies.assign(temp, g.inlined_calls.size() + 1, none);
    instance_copies.assign(temp, g.numInstances(), none);
  }
  for (uint32_t i = 0; i != g.num_args; ++i) {
    const Op &arg = g[OpId(i)];
    OpId v = f.operand(call, i);
    copies[OpId(i)] = arg.flags & ByVal ? copyByVal(f, call, v, g.dereferenceable(OpId(i)), arg.flags & AlignMask) : v;
  }

  for (uint32_t i = 0; i != g.num_args && !is_evaluated; ++i)
    if (isConstant(f[f.operand(call, i)].opc) && s.savings[i].has_folds)
      is_evaluated = evaluate(f, call, g, s, 0, INT_MAX);

  // Where the callee returns to, and which predecessor of it is the call.
  const bool is_straight = !is_invoke && s.blocks.size() == 1 && s.num_returns == 1;
  BlockId rest = BlockId::None, pad = BlockId::None;
  uint32_t rest_edge = 0, pad_edge = 0;
  if (is_invoke) {
    rest = f.succs(at)[0];
    pad = f.succs(at)[1];
    rest_edge = f.predIndex(at, 0);
    pad_edge = f.predIndex(at, 1);
  } else if (!is_straight) {
    rest = f.splitBlock(f.next(call));
  }

  std::span<const BlockId> body = s.blocks;
  auto is_copied = [&](BlockId b) { return !is_evaluated || is_reached[b]; };
  copy_of[entry] = at;
  for (BlockId b : body.subspan(1))
    if (is_copied(b))
      copy_of[b] = f.addBlock();
  for (BlockId b : body) {
    if (!is_copied(b))
      continue;
    BlockId to = copy_of[b];
    OpId last = g.last(b);
    findLivePreds(g, b);
    uint32_t records = ~0u; // Those after the op before.
    bool seen_non_phi = false;
    auto copy_records = [&](uint32_t list) {
      // The value need not dominate the record, or its block is not copied.
      auto get_value = [&](OpId v) {
        bool is_copied = copies[v] != OpId::None || isConstant(g[v].opc) || (is_evaluated && known[v] != OpId::None);
        return is_copied ? getCopy(f, g, v) : OpId::None;
      };
      f.copyRecords(g, list, is_straight ? f.prev(call) : f.last(to), to, get_value,
                    [&](uint32_t i) { return copyInstance(f, g, i); });
    };
    for (OpId op : g.ops(b)) {
      const Op def = g[op];
      if (g.hasRecords() && call_loc) {
        copy_records(records);
        records = g.recordsAfter(op);
        if (def.opc != Opcode::Phi && !std::exchange(seen_non_phi, true))
          copy_records(g.recordsAt(b));
      }
      if (is_evaluated && known[op] != OpId::None)
        continue;
      if (def.opc == Opcode::Phi) {
        copies[op] = f.createPhi(def.type, def.flags, live_preds.size());
        f.attachments[copies[op]] = {copyLoc(f, g, g.attachments[op].loc), g.attachments[op].meta};
        f.append(to, copies[op]);
      } else if (def.opc == Opcode::Alloca) {
        f.insertBefore(f.first(entry), copyOp(f, g, op, def.opc));
      } else if (def.opc == Opcode::Call && is_invoke && m.calls[def.extra].may_unwind) {
        f.append(to, copyOp(f, g, op, Opcode::Invoke));
        BlockId next[] = {f.addBlock(), pad};
        f.setSuccs(to, next);
        f.setPreds(next[0], {{to, 0}});
        f.addPred(pad, {to, 1}, pad_edge);
        to = next[0];
      } else if (def.opc == Opcode::LandingPad && is_invoke) {
        // What it does not catch goes on to the pad of the call.
        OpId copy = copyOp(f, g, op, def.opc), outer = firstNonPhi(f, pad);
        operands.clear();
        for (OpId from : {copy, outer})
          for (OpId v : f.operands(from))
            operands.push(temp, v);
        f.change(copy, def.opc, def.flags | f[outer].flags, operands, 0);
        f.append(to, copy);
      } else if (def.opc == Opcode::Ret || (def.opc == Opcode::Resume && is_invoke)) {
        (def.opc == Opcode::Ret ? returns : resumes)
            .push(temp, {to, def.numOperands() ? getCopy(f, g, g.operand(op, 0)) : OpId::None});
        if (is_straight)
          break;
        f.appendBr(to, copyLoc(f, g, g.attachments[op].loc));
      } else if (op == last && is_evaluated && taken[b] != BlockId::None) {
        f.appendBr(to, copyLoc(f, g, g.attachments[op].loc), copy_of[taken[b]]);
      } else if (is_straight) {
        f.insertBefore(call, copyOp(f, g, op, def.opc));
      } else {
        f.append(to, copyOp(f, g, op, def.opc));
        if (op == last) {
          blocks.clear();
          for (BlockId b2 : g.succs(b))
            blocks.push(temp, copy_of[b2]);
          f.setSuccs(to, blocks);
        }
      }
    }
    last_of[b] = to;
  }
  for (BlockId b : body.subspan(1)) {
    if (!is_copied(b))
      continue;
    findLivePreds(g, b);
    edges.clear();
    for (uint32_t i : live_preds) {
      Edge e = g.predEdge(b, i);
      edges.push(temp, {last_of[e.block], is_evaluated && taken[e.block] != BlockId::None ? 0 : e.index});
    }
    f.setPreds(copy_of[b], edges);
    for (OpId op : g.phis(b)) {
      if (is_evaluated && known[op] != OpId::None)
        continue;
      for (uint32_t i = 0; i != live_preds.size(); ++i)
        f.initOperand(copies[op], i, getCopy(f, g, g.operand(op, live_preds[i])));
    }
  }
  stats.inline_copied += g.numOps();

  if (is_straight) {
    if (returns[0].value != OpId::None)
      f.replaceAllUses(call, returns[0].value);
    f.erase(call);
    return;
  }

  // The result, and the edges to rest.
  OpId result = OpId::None;
  edges.clear();
  for (const Return &r : returns) {
    f.setSuccs(r.from, {rest});
    edges.push(temp, {r.from, 0});
  }
  BlockId from = returns.size() == 1 ? returns[0].from : BlockId::None;
  if (returns.size() == 1)
    result = returns[0].value;
  else if (returns.empty() && f.hasUses(call))
    result = f.getConst(Opcode::ConstPoison, f[call].type, 0);
  if (returns.size() > 1) {
    from = is_invoke ? f.addBlock() : rest;
    f.setPreds(from, edges);
    if (f.hasUses(call)) {
      result = f.createPhi(f[call].type, 0, returns.size());
      if (is_invoke)
        f.append(from, result);
      else
        f.insertBefore(f.first(rest), result);
      for (uint32_t i = 0; i != returns.size(); ++i)
        f.initOperand(result, i, returns[i].value);
    }
    if (is_invoke)
      f.appendBr(from, 0, rest);
  }
  if (result != OpId::None)
    f.replaceAllUses(call, result);
  if (is_invoke && from != BlockId::None)
    f.setPred(rest, rest_edge, {from, 0});
  else if (is_invoke)
    f.removePred(rest, rest_edge);
  else if (returns.size() == 1)
    f.setPreds(rest, edges);

  if (!resumes.empty())
    addResumes(f, pad, pad_edge);
  if (is_invoke)
    f.removePred(pad, pad_edge);
  f.erase(call);
}

bool Inliner::run(Func &f) {
  const uint32_t caller = graph.indexOf(f);
  sites.clear();
  histories.clear();
  estimateFrequencies(f);
  // Only an edge of the call graph says so, and not the position alone.
  auto is_final = [&](uint32_t function) {
    return graph.position[function] < graph.position[caller] && contains(f.imported_arguments, function);
  };
  for (uint32_t i = 0; i != dt.rpo.size(); ++i)
    for (OpId op : f.ops(dt.rpo[i]))
      if (uint32_t callee = isCall(f[op].opc) ? calleeOf(f, m, op) : none;
          callee != none && graph.position[callee] < graph.position[caller]) {
        f[op].flags |= CalleeIsFinal;
        sites.push(temp, {op, frequency[i], none, allArguments(f, op, is_final)});
      }

  bool changed = false;
  // From the last call to the first: each splits its block after itself.
  while (!sites.empty()) {
    Site site = sites.pop();
    uint32_t callee = calleeOf(f, m, site.call);
    FunctionInfo &info = m.functions[callee], &caller_info = m.functions[caller];
    const CallInfo call = m.calls[f[site.call].extra];
    if (info.no_inline || call.no_inline || call.is_pinned)
      continue;
    bool is_recursive = false;
    for (uint32_t h = site.history; h != none; h = histories[h].next)
      is_recursive |= histories[h].function == callee;
    if (is_recursive)
      continue;
    is_evaluated = false;
    const InlineSummary &s = graph.summaries[callee];
    bool always = info.always_inline || call.always_inline;
    if (s.is_fixed || (info.personality && caller_info.personality && info.personality != caller_info.personality) ||
        (!always &&
         (info.features != caller_info.features || (graph.is_recursive[caller] && s.stack_size > max_recursive_stack) ||
          !isWorthwhile(f, site, callee, s))))
      continue;

    inlineCall(f, site, callee, s);
    changed = true;
    ++stats.inlined;
    if (!caller_info.personality)
      caller_info.personality = info.personality;
    f.is_null_valid |= graph[callee].is_null_valid;
    inlined.push({caller, callee});
    uint32_t history = histories.push(temp, {callee, site.history});
    for (const Site &inner : s.sites) {
      const OpId copy = copies[inner.call];
      if (copy == OpId::None)
        continue;
      // A call of a parameter that is now one of a function.
      if (!(f[copy].flags & CalleeIsFinal)) {
        if (!site.args_are_final || calleeOf(f, m, copy) == none)
          continue;
        f[copy].flags |= CalleeIsFinal;
      }
      sites.push(temp, {copy, site.frequency * inner.frequency, history, site.args_are_final && inner.args_are_final});
    }
  }
  if (changed)
    dt.of = nullptr;
  return changed;
}
} // namespace miniopt
