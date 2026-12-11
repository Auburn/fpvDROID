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
  if (name == "slow") {
    std::vector<int> slow;
    for (size_t c = 0; c < capacity.size(); c++)
      if (capacity[c] == slowest) slow.push_back(static_cast<int>(c));
    return slow;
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

// The cores the calling thread may run on, in rising order. None: the OS does not say.
std::vector<int> cores_now() {
  static const int n = static_cast<int>(std::min<long>(CPU_SETSIZE, sysconf(_SC_NPROCESSORS_CONF)));
  cpu_set_t set;
  CPU_ZERO(&set);
  std::vector<int> out;
  if (sched_getaffinity(0, sizeof set, &set) != 0) return out;
  for (int c = 0; c < n; c++)
    if (CPU_ISSET(c, &set)) out.push_back(c);
  return out;
}

std::string list_of(const std::vector<int> &cores) {
  std::string list;
  for (int c : cores) list += (list.empty() ? "" : ",") + std::to_string(c);
  return list;
}

// The same as the kernel writes a mask (/proc's Cpus_allowed_list, a cpuset's cpus): 0-3,6-7.
std::string ranges_of(const std::vector<int> &cores) {
  std::string list;
  for (size_t i = 0; i < cores.size(); i++) {
    size_t j = i;
    while (j + 1 < cores.size() && cores[j + 1] == cores[j] + 1) j++;
    list += (list.empty() ? "" : ",") + std::to_string(cores[i]);
    if (j > i) list += "-" + std::to_string(cores[j]);
    i = j;
  }
  return list.empty() ? "none" : list;
}
}  // namespace
#endif

KeepRule::KeepRule(Cores want) : _want(std::move(want)) {
  std::sort(_want.begin(), _want.end());
  _want.erase(std::unique(_want.begin(), _want.end()), _want.end());
}

KeepRule::Look KeepRule::look(const Cores &now, const std::function<bool(const Cores &)> &ask) {
  if (_want.empty()) return Look::Nothing;
  const bool first = _first;
  if (!first) {
    if (now.empty()) return Look::Nothing;
    if (std::includes(_want.begin(), _want.end(), now.begin(), now.end())) {
      const bool given_back = _refused;
      _refused = false;
      return given_back ? Look::PutBack : Look::Nothing;
    }
    if (_refused && now == _refused_at) return Look::Nothing;
  }
  _first = false;
  if (ask(_want)) {
    _refused = false;
    return first ? Look::First : Look::PutBack;
  }
  const bool said = _refused;
  _refused = true, _refused_at = now;
  return said ? Look::Nothing : Look::Refused;
}

CoreKeeper::CoreKeeper(const char *what, bool on) : _what(what) {
#if defined(__linux__)
  if (!on) {
    KP_LOGI("radio: %s thread left to the OS (KP_FAST_CPUS=0)", what);
    return;
  }
  static const std::vector<int> cores = cores_named(core_capacities(), "fast");
  _rule = KeepRule(cores);
  look();
#else
  (void)on;
#endif
}

CoreKeeper::CoreKeeper(const char *what, std::vector<int> cores, const char *why)
    : _what(what), _why(why && *why ? std::string(" (") + why + ")" : ""), _rule(std::move(cores)) {
  look();
}

bool CoreKeeper::look() {
#if defined(__linux__)
  if (_rule.wanted().empty()) return false;
  const std::vector<int> now = cores_now();
  int err = 0;
  bool asked = false;
  const KeepRule::Look l = _rule.look(now, [&](const std::vector<int> &want) {
    cpu_set_t set;
    CPU_ZERO(&set);
    for (int c : want) CPU_SET(c, &set);
    asked = true;
    if (sched_setaffinity(0, sizeof set, &set) == 0) return true;
    err = errno;
    return false;
  });
  if (l == KeepRule::Look::Nothing) return false;
  const std::string cores = list_of(_rule.wanted()) + _why;
  switch (l) {
  case KeepRule::Look::Nothing: break;
  case KeepRule::Look::First: KP_LOGI("radio: %s thread on cores %s: ok", _what.c_str(), cores.c_str()); break;
  case KeepRule::Look::PutBack:
    if (asked)
      KP_LOGI("radio: %s thread on cores %s again (the OS had it on %s)", _what.c_str(), cores.c_str(),
              ranges_of(now).c_str());
    else
      KP_LOGI("radio: %s thread on cores %s again (the OS gave them back)", _what.c_str(), cores.c_str());
    break;
  case KeepRule::Look::Refused:
    KP_LOGI("radio: %s thread on cores %s: %s (the OS has it on %s)", _what.c_str(), cores.c_str(),
            std::strerror(err), ranges_of(now).c_str());
    break;
  }
  return l == KeepRule::Look::PutBack;
#else
  return false;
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
  std::vector<int> cores = cores_named(core_capacities(), name);
  if (cores.empty()) {
    KP_LOGI("radio: usb stream thread left to the OS (KP_STREAM_CPUS=%s: no such cores here)", name);
    return;
  }
  _cores = CoreKeeper("usb stream", std::move(cores), (std::string("KP_STREAM_CPUS=") + name).c_str());
#endif
}

bool StreamThread::tick(double now_s, ThreadCost *out) {
  if (now_s < _next_s) return false;
  _next_s = now_s + 1;
  _cores.look();
  return thread_cost(out);
}

}  // namespace kp
