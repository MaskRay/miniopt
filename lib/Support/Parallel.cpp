//===- Parallel.cpp - Loops on several threads ----------------------------===//
#include "Support/Parallel.h"

namespace miniopt {
ThreadPool::ThreadPool(unsigned num_threads) : arenas(num_threads) {
  for (unsigned thread = 1; thread < num_threads; ++thread)
    workers.emplace_back([this, thread] { workerMain(thread); });
}

ThreadPool::~ThreadPool() {
  is_stopping.store(true, std::memory_order_relaxed);
  epoch.fetch_add(1, std::memory_order_release);
  epoch.notify_all();
  for (std::thread &t : workers)
    t.join();
}

void ThreadPool::workerMain(unsigned thread) {
  for (uint32_t last = 0;;) {
    epoch.wait(last, std::memory_order_acquire);
    last = epoch.load(std::memory_order_acquire);
    if (is_stopping.load(std::memory_order_relaxed))
      return;
    // The job may be over. If the next one is open already, join that.
    uint32_t n = joined.load(std::memory_order_relaxed);
    while ((n & open_bit) &&
           !joined.compare_exchange_weak(n, n + 1, std::memory_order_acquire, std::memory_order_relaxed))
      ;
    if (!(n & open_bit))
      continue;
    work(*job.load(std::memory_order_relaxed), thread);
    if (joined.fetch_sub(1, std::memory_order_release) == 1)
      joined.notify_all();
  }
}

void ThreadPool::run(Job &new_job) {
  job.store(&new_job, std::memory_order_relaxed);
  joined.store(open_bit, std::memory_order_release);
  epoch.fetch_add(1, std::memory_order_release);
  epoch.notify_all();
  work(new_job, 0);
  uint32_t n = joined.fetch_and(~open_bit, std::memory_order_acquire) & ~open_bit;
  for (; n; n = joined.load(std::memory_order_acquire))
    joined.wait(n, std::memory_order_acquire);
}
} // namespace miniopt
