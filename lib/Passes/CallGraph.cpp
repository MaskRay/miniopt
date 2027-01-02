//===- CallGraph.cpp - Which function to optimize when --------------------===//
#include "Passes/Passes.h"
#include <algorithm>

namespace miniopt {
CallGraph::CallGraph(ModuleInfo &m, std::span<const Func> funcs)
    : m(m), funcs(funcs), references(funcs.size()), summaries(funcs.size()), call_infos(funcs.size()) {
  // The callees of a function are a slice of callees.
  struct Frame {
    uint32_t function, next, end;
  };
  OwnedVec<Frame> stack;
  OwnedVec<uint32_t> callees;
  OwnedVec<Call> all_calls, arguments;
  // Tarjan's algorithm for the cycles: the functions whose cycles may not be
  // complete, and the first of them that each function reaches, or none.
  OwnedVec<uint32_t> open, lowest;
  lowest.assign(funcs.size(), none);
  is_recursive.assign(funcs.size(), false);
  auto enter = [&](uint32_t function) {
    lowest[function] = open.push(function);
    uint32_t begin = callees.size();
    const Func &f = funcs[function];
    for (uint32_t callee : f.imported_callees) {
      ++m.functions[callee].num_calls;
      callees.push(callee);
      all_calls.push({function, callee});
    }
    // A call through a parameter may become direct. The function must be finished then.
    for (uint32_t argument : f.imported_arguments) {
      ++m.functions[argument].num_calls;
      callees.push(argument);
      arguments.push({function, argument});
    }
    stack.push({function, begin, callees.size()});
  };
  position.assign(funcs.size(), none);
  for (uint32_t root = 0; root != funcs.size(); ++root) {
    if (position[root] != none)
      continue;
    position[root] = none - 1;
    enter(root);
    while (!stack.empty()) {
      Frame &top = stack.back();
      if (top.next == top.end) {
        const uint32_t function = top.function, first = lowest[function];
        position[function] = order.push(function);
        stack.pop();
        if (open[first] != function) {
          lowest[stack.back().function] = std::min(lowest[stack.back().function], first);
          continue;
        }
        for (uint32_t i = first; i != open.size(); ++i) {
          is_recursive[open[i]] |= open.size() - first > 1;
          lowest[open[i]] = none;
        }
        open.shrink(first);
        continue;
      }
      uint32_t callee = callees[top.next++];
      if (position[callee] != none) {
        lowest[top.function] = std::min(lowest[top.function], lowest[callee]);
        is_recursive[callee] |= callee == top.function;
        continue;
      }
      position[callee] = none - 1;
      enter(callee);
    }
    callees.clear();
  }
  OwnedVec<bool> is_called_before;
  is_called_before.assign(funcs.size(), false);
  for (Call c : all_calls)
    if (position[c.callee] < position[c.caller])
      calls.push(c);
    else if (c.callee != c.caller)
      is_called_before[c.callee] = true;
  for (Call c : arguments)
    if (position[c.callee] < position[c.caller])
      calls.push(c);
  for (uint32_t i = 0; i != m.calls.size(); ++i) {
    if (m.calls[i].callee == ~0u)
      continue;
    uint32_t function = m.symbols[m.calls[i].callee].function;
    if (function != none && !is_called_before[function] && m.functions[function].is_exact &&
        m.functions[function].signature == m.calls[i].signature)
      call_infos[function].push(i);
  }
}

// The operand of `op` that is the address to which it only writes, or ~0u.
static uint32_t writtenOperand(const Func &f, const ModuleInfo &m, OpId op) {
  const Op &def = f[op];
  if (def.opc == Opcode::Store && !(def.flags & Volatile))
    return 1;
  if (def.opc == Opcode::Call && isMemIntrinsic(m.calls[def.extra].kind) && !f.constBits(f.operand(op, 3)))
    return 0;
  return ~0u;
}

// Whether `u`, a use of an address, leads only to writes.
static bool onlyWrites(const Func &f, const ModuleInfo &m, UseRef u) {
  if (f[u.user].opc != Opcode::GEP)
    return writtenOperand(f, m, u.user) == u.n;
  for (UseRef v : f.uses(u.user))
    if (!onlyWrites(f, m, v))
      return false;
  return true;
}

void CallGraph::recordReferences(const Func &f) {
  References &to = references[indexOf(f)];
  for (uint32_t b = 0; b != f.numBlocks(); ++b)
    for (OpId op : f.ops(BlockId(b))) {
      OperandRange operands = f.operands(op);
      for (uint32_t i = 0; i != operands.size(); ++i) {
        const Op &v = f[operands[i]];
        if (v.opc != Opcode::ConstSymbol)
          continue;
        const SymbolInfo &symbol = m.symbols[v.extra];
        if (symbol.function != none)
          to.functions.push(symbol.function);
        else if (symbol.is_uncaptured)
          (onlyWrites(f, m, {op, i}) ? to.written : to.read).push(v.extra);
      }
    }
}

void CallGraph::findDead(OwnedVec<bool> &is_dead) const {
  OwnedVec<uint32_t> live;
  is_dead.assign(funcs.size(), true);
  auto visit = [&](uint32_t function) {
    if (std::exchange(is_dead[function], false))
      live.push(function);
  };
  for (uint32_t i = 0; i != funcs.size(); ++i)
    if (!m.functions[i].is_discardable)
      visit(i);
  while (!live.empty())
    for (uint32_t function : references[live.pop()].functions)
      visit(function);
}

void CallGraph::removeUnreadStores(std::span<Func> funcs, const Vec<bool> &is_dead) const {
  OwnedVec<bool> is_read;
  is_read.assign(m.symbols.size(), false);
  for (uint32_t i = 0; i != funcs.size(); ++i)
    if (!is_dead[i])
      for (uint32_t symbol : references[i].read)
        is_read[symbol] = true;
  for (uint32_t i = 0; i != m.symbols.size(); ++i)
    if (m.symbols[i].is_uncaptured && !is_read[i])
      m.symbols.update(i, [](SymbolInfo &s) { s.is_dead = true; });
  for (uint32_t i = 0; i != funcs.size(); ++i) {
    if (is_dead[i] ||
        std::ranges::none_of(references[i].written, [&](uint32_t symbol) { return m.symbols[symbol].is_dead; }))
      continue;
    Func &f = funcs[i];
    for (uint32_t b = 0; b != f.numBlocks(); ++b)
      for (OpId store : f.ops(BlockId(b))) {
        uint32_t n = writtenOperand(f, m, store);
        if (n == ~0u)
          continue;
        OpId v = f.operand(store, n);
        while (f[v].opc == Opcode::GEP)
          v = f.operand(v, 0);
        if (f[v].opc == Opcode::ConstSymbol && m.symbols[f[v].extra].is_dead)
          f.erase(store);
      }
    f.removeDead(m);
  }
}
} // namespace miniopt
