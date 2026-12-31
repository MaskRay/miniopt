//===- Scheduler.cpp - Hands out functions to threads ---------------------===//
#include "Passes/Passes.h"
#include <algorithm>

namespace miniopt {
Scheduler::Scheduler(const CallGraph &graph, std::span<const Func> funcs) : num_waiting(funcs.size()) {
  const uint32_t num = funcs.size();
  first_caller.assign(num + 1, 0);
  num_pending.assign(num, 0);
  callers.extend(graph.calls.size());
  for (CallGraph::Call c : graph.calls) {
    ++first_caller[c.callee];
    ++num_pending[c.caller];
  }
  for (uint32_t i = 0; i != num; ++i)
    first_caller[i + 1] += first_caller[i];
  for (CallGraph::Call c : graph.calls)
    callers[--first_caller[c.callee]] = c.caller;
  urgency.assign(num, 0);
  for (uint32_t j = num; j--;) {
    uint32_t i = graph.order[j];
    for (uint32_t caller : callers.slice(first_caller[i], first_caller[i + 1] - first_caller[i]))
      urgency[i] = std::max(urgency[i], urgency[caller]);
    urgency[i] += funcs[i].numOps();
    if (!num_pending[i])
      ready.push(i);
  }
  std::ranges::make_heap(ready, [this](uint32_t a, uint32_t b) { return isLess(a, b); });
}

uint32_t Scheduler::next(uint32_t finished) {
  auto less = [this](uint32_t a, uint32_t b) { return isLess(a, b); };
  std::unique_lock<std::mutex> lock(mutex);
  if (finished != none)
    for (uint32_t caller : callers.slice(first_caller[finished], first_caller[finished + 1] - first_caller[finished]))
      if (!--num_pending[caller]) {
        ready.push(caller);
        std::ranges::push_heap(ready, less);
        // This thread takes one itself.
        if (ready.size() > 1)
          changed.notify_one();
      }
  changed.wait(lock, [&] { return !ready.empty() || !num_waiting; });
  if (!num_waiting)
    return none;
  std::ranges::pop_heap(ready, less);
  uint32_t function = ready.back();
  ready.pop();
  if (!--num_waiting)
    changed.notify_all();
  return function;
}
} // namespace miniopt
