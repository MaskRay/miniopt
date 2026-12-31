//===- Counters.cpp - Performance counters of a program region ------------===//
#include "Counters.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <linux/perf_event.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace bench {
static int openEvent(uint32_t type, uint64_t config, int group = -1, bool is_group = false) {
  perf_event_attr a;
  memset(&a, 0, sizeof(a));
  a.size = sizeof(a);
  a.type = type;
  a.config = config;
  a.disabled = group < 0;
  a.inherit = !is_group;
  if (is_group)
    a.read_format = PERF_FORMAT_GROUP;
  a.exclude_kernel = 1;
  a.exclude_hv = 1;
  return syscall(SYS_perf_event_open, &a, 0, -1, group, 0);
}

// The PMU type of Intel's P-cores, or 0 on a host with one core type.
static uint32_t corePMU() {
  uint32_t type = 0;
  if (FILE *f = fopen("/sys/bus/event_source/devices/cpu_core/type", "r")) {
    if (fscanf(f, "%u", &type) != 1)
      type = 0;
    fclose(f);
  }
  return type;
}

static double nowMs() {
  using namespace std::chrono;
  return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

Counters::Counters() {
  uint32_t type = corePMU();
  // cpu_clk_unhalted.thread, inst_retired.any_p, longest_lat_cache.miss.
  static const uint64_t configs[3] = {0x003c, 0x00c0, 0x412e};
  // The kernel's choice for the last one need not be L3.
  static const uint64_t generic[3] = {PERF_COUNT_HW_CPU_CYCLES, PERF_COUNT_HW_INSTRUCTIONS, PERF_COUNT_HW_CACHE_MISSES};
  for (int i = 0; i != 3; ++i)
    fds[i] = type ? openEvent(type, configs[i]) : openEvent(PERF_TYPE_HARDWARE, generic[i]);
  if (fds[0] >= 0 && fds[1] >= 0 && fds[2] >= 0)
    leader = fds[0];
  // slots, then topdown-{retiring,bad-spec,fe-bound,be-bound,br-mispredict,
  // fetch-lat,mem-bound}.
  static const uint64_t metrics[8] = {0x0400, 0x8000, 0x8100, 0x8200, 0x8300, 0x8500, 0x8600, 0x8700};
  for (int i = 0; type && i != 8; ++i)
    if (!i || topdown_fds[0] >= 0)
      topdown_fds[i] = openEvent(type, metrics[i], i ? topdown_fds[0] : -1, true);
}

Counters::~Counters() {
  for (int fd : fds)
    if (fd >= 0)
      close(fd);
  for (int fd : topdown_fds)
    if (fd >= 0)
      close(fd);
}

void Counters::start() {
  rusage u;
  getrusage(RUSAGE_SELF, &u);
  sys_start = u.ru_stime.tv_sec * 1e3 + u.ru_stime.tv_usec / 1e3;
  fault_start = u.ru_minflt;
  if (valid())
    for (int fd : fds) {
      ioctl(fd, PERF_EVENT_IOC_RESET, 0);
      ioctl(fd, PERF_EVENT_IOC_ENABLE, 0);
    }
  if (topdown_fds[7] >= 0) {
    ioctl(topdown_fds[0], PERF_EVENT_IOC_RESET, PERF_IOC_FLAG_GROUP);
    ioctl(topdown_fds[0], PERF_EVENT_IOC_ENABLE, PERF_IOC_FLAG_GROUP);
  }
  wall_start = nowMs();
}

Sample Counters::stop() {
  Sample s;
  s.wall_ms = nowMs() - wall_start;
  if (topdown_fds[7] >= 0) {
    ioctl(topdown_fds[0], PERF_EVENT_IOC_DISABLE, PERF_IOC_FLAG_GROUP);
    uint64_t values[9] = {};
    if (read(topdown_fds[0], values, sizeof(values)) == sizeof(values))
      memcpy(s.topdown, values + 1, sizeof(s.topdown));
  }
  if (valid()) {
    uint64_t *out[3] = {&s.cycles, &s.instructions, &s.l3_misses};
    for (int fd : fds)
      ioctl(fd, PERF_EVENT_IOC_DISABLE, 0);
    for (int i = 0; i != 3; ++i)
      if (read(fds[i], out[i], sizeof(uint64_t)) != sizeof(uint64_t))
        *out[i] = 0;
  }
  rusage u;
  getrusage(RUSAGE_SELF, &u);
  s.sys_ms = u.ru_stime.tv_sec * 1e3 + u.ru_stime.tv_usec / 1e3 - sys_start;
  s.minor_faults = u.ru_minflt - fault_start;
  return s;
}

uint64_t rssAnonKiB() {
  char buf[4096];
  int fd = open("/proc/self/status", O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    return 0;
  ssize_t n = read(fd, buf, sizeof(buf) - 1);
  close(fd);
  if (n <= 0)
    return 0;
  buf[n] = 0;
  unsigned long long kib = 0;
  if (const char *p = strstr(buf, "RssAnon:"))
    sscanf(p, "RssAnon: %llu", &kib);
  return kib;
}

void PeakRss::start() {
  done = false;
  peak = rssAnonKiB();
  sampler = std::thread([this] {
    while (!done.load(std::memory_order_relaxed)) {
      uint64_t now = rssAnonKiB();
      if (now > peak.load(std::memory_order_relaxed))
        peak.store(now, std::memory_order_relaxed);
      usleep(1000);
    }
  });
}

uint64_t PeakRss::stop() {
  done = true;
  sampler.join();
  return std::max(peak.load(), rssAnonKiB());
}

std::string toJSON(const Sample &s) {
  char buf[1024];
  const uint64_t *t = s.topdown;
  snprintf(buf, sizeof(buf),
           "{\"cycles\": %llu, \"instructions\": %llu, \"l3_misses\": %llu, "
           "\"wall_ms\": %.3f, \"sys_ms\": %.3f, \"minor_faults\": %llu, "
           "\"slots\": %llu, \"retiring\": %llu, \"bad_spec\": %llu, "
           "\"fe_bound\": %llu, \"be_bound\": %llu, \"mispredict\": %llu, "
           "\"fetch_lat\": %llu, \"mem_bound\": %llu}",
           (unsigned long long)s.cycles, (unsigned long long)s.instructions, (unsigned long long)s.l3_misses, s.wall_ms,
           s.sys_ms, (unsigned long long)s.minor_faults, (unsigned long long)t[0], (unsigned long long)t[1],
           (unsigned long long)t[2], (unsigned long long)t[3], (unsigned long long)t[4], (unsigned long long)t[5],
           (unsigned long long)t[6], (unsigned long long)t[7]);
  return buf;
}
} // namespace bench
