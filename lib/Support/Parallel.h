//===- Parallel.h - Loops on several threads --------------------*- C++ -*-===//
#pragma once

#include "Support/Arena.h"
#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

namespace miniopt {
// Threads that wait for the next loop.
class ThreadPool {
  struct Job {
    void (*run)(void *fn, unsigned thread, uint32_t i);
    void *fn;
    uint32_t size;
    std::atomic<uint32_t> next{0};
  };
  std::vector<std::thread> workers;
  std::vector<Arena> arenas;
  std::atomic<Job *> job{nullptr};
  std::atomic<bool> is_stopping{false};
  // Grows with each job. The workers wait for it.
  alignas(64) std::atomic<uint32_t> epoch{0};
  // The number of workers in the job, and open_bit while more may join: run()
  // does not wait for those that are asleep.
  alignas(64) std::atomic<uint32_t> joined{0};
  static constexpr uint32_t open_bit = 1u << 31;

  static void work(Job &job, unsigned thread) {
    for (uint32_t i; (i = job.next.fetch_add(1, std::memory_order_relaxed)) < job.size;)
      job.run(job.fn, thread, i);
  }
  void workerMain(unsigned thread);
  void run(Job &job);

public:
  // The threads include the one that calls parallelFor().
  explicit ThreadPool(unsigned num_threads);
  ~ThreadPool();
  unsigned size() const { return workers.size() + 1; }
  // For what `thread` allocates. Other threads may release it to theirs.
  Arena &arena(unsigned thread) { return arenas[thread]; }

  // Calls fn(thread, i) for each i below `n`, where thread is below size().
  // `fn` does not call this again.
  template <class Fn> void parallelFor(uint32_t n, Fn fn) {
    Job job{[](void *fn, unsigned thread, uint32_t i) { (*static_cast<Fn *>(fn))(thread, i); }, &fn, n};
    if (n > 1 && !workers.empty())
      run(job);
    else
      work(job, 0);
  }
};
} // namespace miniopt
