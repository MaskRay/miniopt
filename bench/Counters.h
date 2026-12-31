//===- Counters.h - Performance counters of a program region ----*- C++ -*-===//
#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>

namespace bench {
struct Sample {
  uint64_t cycles = 0, instructions = 0, l3_misses = 0;
  double wall_ms = 0, sys_ms = 0;
  uint64_t minor_faults = 0;
  // Slots, then those retiring, lost to bad speculation, the front end, the
  // back end, and of these to mispredicts, fetch latency and memory.
  uint64_t topdown[8] = {};
};

// User-mode counters of the P-core PMU for the calling thread and the threads
// it starts later. All zero if the counters cannot be opened.
class Counters {
public:
  Counters();
  ~Counters();
  void start();
  Sample stop();
  bool valid() const { return leader >= 0; }

private:
  int leader = -1, fds[3] = {-1, -1, -1};
  // One group that counts the calling thread only.
  int topdown_fds[8] = {-1, -1, -1, -1, -1, -1, -1, -1};
  double wall_start = 0, sys_start = 0;
  uint64_t fault_start = 0;
};

// RssAnon of this process in KiB.
uint64_t rssAnonKiB();

// Samples RssAnon every millisecond. Use it in runs that are not timed.
class PeakRss {
public:
  void start();
  uint64_t stop();

private:
  std::atomic<bool> done{false};
  std::atomic<uint64_t> peak{0};
  std::thread sampler;
};

std::string toJSON(const Sample &s);
} // namespace bench
