#include "thread_placement.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>
#include <unistd.h>

#include "log.h"

namespace kp {

void boost_thread(const char *what) {
  const int tid = static_cast<int>(gettid());
  const int rc = setpriority(PRIO_PROCESS, tid, -10);
#if defined(__linux__)
  char name[16];  // the kernel keeps 15 characters
  std::snprintf(name, sizeof name, "%s", what);
  pthread_setname_np(pthread_self(), name);
#endif
  KP_LOGI("radio: %s thread %d nice -10: %s", what, tid, rc == 0 ? "ok" : "refused");
}

std::vector<int> cores_named(const std::vector<long> &capacity, std::string_view name) {
  if (capacity.empty() || *std::min_element(capacity.begin(), capacity.end()) <= 0) return {};
  const long slowest = *std::min_element(capacity.begin(), capacity.end());
  const auto top = std::max_element(capacity.begin(), capacity.end());
  std::vector<int> fast;
  for (size_t c = 0; c < capacity.size(); c++)
    if (capacity[c] > slowest) fast.push_back(static_cast<int>(c));
  if (fast.size() < 2) return {};
  const int fastest = static_cast<int>(top - capacity.begin());
  const bool one = std::count(capacity.begin(), capacity.end(), *top) == 1;
  if (name == "fast") return fast;
  if (name == "fastest" && one) return {fastest};
  if (name == "others") {
    if (one) fast.erase(std::remove(fast.begin(), fast.end(), fastest), fast.end());
    return fast;
  }
  return {};
}

#if defined(__linux__)
namespace {
// Each core's capacity, by its cpu_capacity, else its top clock. Empty: nothing readable.
std::vector<long> core_capacities() {
  const auto read = [](int c, const char *leaf) {
    char path[96];
    std::snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/%s", c, leaf);
    long v = -1;
    if (FILE *f = std::fopen(path, "r")) {
      if (std::fscanf(f, "%ld", &v) != 1) v = -1;
      std::fclose(f);
    }
    return v;
  };
  const int n = static_cast<int>(sysconf(_SC_NPROCESSORS_CONF));
  std::vector<long> cap(std::max(n, 0));
  for (const char *leaf : {"cpu_capacity", "cpufreq/cpuinfo_max_freq"}) {
    bool all = n > 0;
    for (int c = 0; c < n && all; c++) all = (cap[c] = read(c, leaf)) > 0;
    if (all) break;
    cap.assign(cap.size(), -1);
  }
  if (cap.empty() || cap[0] <= 0) return {};
  return cap;
}

// The calling thread on these cores, unless it is on just these already (none: left as it is). True if it had to
// ask the OS; *ok then says whether the OS agreed (not when none of them is in the app's cpuset at the time).
bool keep_on_cores(const std::vector<int> &cores, bool *ok = nullptr) {
  if (cores.empty()) return false;
  cpu_set_t want, now;
  CPU_ZERO(&want);
  for (int c : cores) CPU_SET(c, &want);
  if (sched_getaffinity(0, sizeof now, &now) == 0 && CPU_EQUAL(&now, &want)) return false;
  const int rc = sched_setaffinity(0, sizeof want, &want);
  if (ok) *ok = rc == 0;
  return true;
}
}  // namespace
#endif

void keep_off_slow_cores(const char *what, bool on) {
#if defined(__linux__)
  if (!on) {
    KP_LOGI("radio: %s thread left to the OS (KP_FAST_CPUS=0)", what);
    return;
  }
  static const std::vector<int> cores = cores_named(core_capacities(), "fast");
  if (cores.empty()) return;
  cpu_set_t set;
  CPU_ZERO(&set);
  std::string list;
  for (int c : cores) {
    CPU_SET(c, &set);
    list += (list.empty() ? "" : ",") + std::to_string(c);
  }
  const int rc = sched_setaffinity(0, sizeof set, &set);
  KP_LOGI("radio: %s thread on cores %s: %s", what, list.c_str(), rc == 0 ? "ok" : std::strerror(errno));
#else
  (void)what;
  (void)on;
#endif
}

#if defined(__linux__)
int fastest_core(bool *alone) {
  int best = -1, as_fast = 0;
  long best_khz = -1;
  for (int c = 0; c < CPU_SETSIZE; c++) {
    char path[96];
    std::snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", c);
    FILE *f = std::fopen(path, "r");
    if (!f) continue;
    long khz = 0;
    if (std::fscanf(f, "%ld", &khz) == 1) {
      if (khz > best_khz) best_khz = khz, best = c, as_fast = 0;
      as_fast += khz == best_khz;
    }
    std::fclose(f);
  }
  if (alone) *alone = as_fast == 1;
  return best;
}

bool keep_on_core(int cpu) {
  if (cpu < 0) return false;
  cpu_set_t now;
  if (sched_getaffinity(0, sizeof now, &now) == 0 && CPU_COUNT(&now) == 1 && CPU_ISSET(cpu, &now)) return false;
  cpu_set_t want;
  CPU_ZERO(&want);
  CPU_SET(cpu, &want);
  return sched_setaffinity(0, sizeof want, &want) == 0;
}

void any_core() {
  cpu_set_t all;
  CPU_ZERO(&all);
  for (int c = 0; c < CPU_SETSIZE; c++) CPU_SET(c, &all);
  sched_setaffinity(0, sizeof all, &all);
}
#else
int fastest_core(bool *alone) {
  if (alone) *alone = false;
  return -1;
}
bool keep_on_core(int) { return false; }
void any_core() {}
#endif

bool thread_cost(ThreadCost *out) {
#if defined(__linux__)
  rusage ru;
  if (getrusage(RUSAGE_THREAD, &ru) != 0) return false;
  out->user_s = static_cast<double>(ru.ru_utime.tv_sec) + ru.ru_utime.tv_usec * 1e-6;
  out->kernel_s = static_cast<double>(ru.ru_stime.tv_sec) + ru.ru_stime.tv_usec * 1e-6;
  out->sleeps = static_cast<uint64_t>(ru.ru_nvcsw);
  out->taken_off = static_cast<uint64_t>(ru.ru_nivcsw);
  out->cpu = sched_getcpu();
  out->khz = 0;
  char path[96];
  std::snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_cur_freq", out->cpu);
  if (FILE *f = std::fopen(path, "r")) {
    if (std::fscanf(f, "%ld", &out->khz) != 1) out->khz = 0;
    std::fclose(f);
  }
  return true;
#else
  (void)out;
  return false;
#endif
}

StreamThread::StreamThread() {
  boost_thread("usb stream");
#if defined(__linux__)
  const char *name = std::getenv("KP_STREAM_CPUS");
  if (!name || !*name) return;
  _cores = cores_named(core_capacities(), name);
  std::string list;
  for (int c : _cores) list += (list.empty() ? "" : ",") + std::to_string(c);
  bool ok = true;
  if (_cores.empty()) {
    KP_LOGI("radio: usb stream thread left to the OS (KP_STREAM_CPUS=%s: no such cores here)", name);
  } else if (keep_on_cores(_cores, &ok)) {
    KP_LOGI("radio: usb stream thread on cores %s (KP_STREAM_CPUS=%s): %s", list.c_str(), name,
            ok ? "ok" : std::strerror(errno));
  }
#endif
}

bool StreamThread::tick(double now_s, ThreadCost *out) {
  if (now_s < _next_s) return false;
  _next_s = now_s + 1;
#if defined(__linux__)
  keep_on_cores(_cores);
#endif
  return thread_cost(out);
}

}  // namespace kp
