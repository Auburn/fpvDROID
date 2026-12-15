// SPDX-License-Identifier: GPL-2.0-or-later
//
// Where the time goes: each stage of the receiver adds what it took, and now and then the app writes one line with the
// stages' share (of one core), the busiest threads, and how warm the phone is. Cheap enough to leave on (a clock read
// and an atomic add a stage).
#pragma once
#include <algorithm>
#include <atomic>
#include <dirent.h>
#include <unistd.h>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace perf {

enum Stage { kUsbBank, kDemod, kFec, kSend, kDecoderWait, kStages };
inline const char *const kNames[kStages] = {"usb bank", "demod+fec", "fec", "reply send", "decoder wait"};

struct Cell {
  std::atomic<uint64_t> total_us{0}, count{0}, worst_us{0};
};
inline Cell g_cells[kStages];
inline std::atomic<uint64_t> g_drops{0}, g_lost_banks{0};  // samples chunks dropped for being behind, banks the chip lost

inline void add(Stage s, uint64_t us) {
  Cell &c = g_cells[s];
  c.total_us += us, c.count++;
  uint64_t w = c.worst_us.load(std::memory_order_relaxed);
  while (us > w && !c.worst_us.compare_exchange_weak(w, us, std::memory_order_relaxed)) {
  }
}

struct Scope {
  Stage s;
  std::chrono::steady_clock::time_point t = std::chrono::steady_clock::now();
  explicit Scope(Stage st) : s(st) {}
  ~Scope() { add(s, uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t).count())); }
};

inline std::string slurp(const std::string &path, size_t max = 256) {
  std::string out;
  if (FILE *f = std::fopen(path.c_str(), "r")) {
    char buf[512];
    const size_t n = std::fread(buf, 1, std::min(sizeof buf, max), f);
    out.assign(buf, n);
    std::fclose(f);
  }
  while (!out.empty() && (out.back() == '\n' || out.back() == ' ')) out.pop_back();
  return out;
}

// The phone's warmth: the battery's, and the SoC zones the app is allowed to read (degrees C).
inline std::string heat() {
  std::string s;
  const std::string bat = slurp("/sys/class/power_supply/battery/temp");
  if (!bat.empty()) s += " battery " + std::to_string(std::atoi(bat.c_str()) / 10.0).substr(0, 4) + "C";
  int shown = 0;
  for (int z = 0; z < 40 && shown < 4; z++) {
    const std::string dir = "/sys/class/thermal/thermal_zone" + std::to_string(z);
    const std::string type = slurp(dir + "/type", 40), t = slurp(dir + "/temp", 16);
    if (type.empty() || t.empty()) continue;
    if (type.find("cpu") == std::string::npos && type.find("soc") == std::string::npos && type.find("gpu") == std::string::npos &&
        type.find("skin") == std::string::npos)
      continue;
    int v = std::atoi(t.c_str());
    if (v > 1000) v /= 1000;
    s += " " + type + " " + std::to_string(v) + "C", shown++;
  }
  const std::string freq = slurp("/sys/devices/system/cpu/cpu7/cpufreq/scaling_cur_freq", 16);
  if (!freq.empty()) s += " cpu7 " + std::to_string(std::atoi(freq.c_str()) / 1000) + "MHz";
  return s;
}

// CPU time of each thread of the app between two calls, busiest first: "name %".
class Threads {
public:
  std::string top(int count, double seconds) {
    std::vector<std::pair<double, std::string>> now;
    std::vector<Seen> seen;
    for (int tid : list()) {
      const std::string st = slurp("/proc/self/task/" + std::to_string(tid) + "/stat", 400);
      const size_t open = st.find('('), close = st.rfind(')');
      if (open == std::string::npos || close == std::string::npos) continue;
      const std::string name = st.substr(open + 1, close - open - 1);
      unsigned long ut = 0, stt = 0;
      std::sscanf(st.c_str() + close + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %lu %lu", &ut, &stt);
      seen.push_back({tid, ut + stt});
      for (const Seen &p : _prev)
        if (p.tid == tid) {
          const double pct = double(ut + stt - p.ticks) / sysconf(_SC_CLK_TCK) / seconds * 100;
          if (pct >= 1) now.push_back({pct, name});
        }
    }
    _prev = seen;
    std::sort(now.begin(), now.end(), [](auto &a, auto &b) { return a.first > b.first; });
    std::string out;
    for (int i = 0; i < count && i < int(now.size()); i++) {
      char b[64];
      std::snprintf(b, sizeof b, " %s %.0f%%", now[size_t(i)].second.c_str(), now[size_t(i)].first);
      out += b;
    }
    return out;
  }

private:
  struct Seen {
    int tid;
    unsigned long ticks;
  };
  std::vector<Seen> _prev;
  static std::vector<int> list() {
    std::vector<int> t;
    if (DIR *d = opendir("/proc/self/task")) {
      while (const dirent *e = readdir(d))
        if (e->d_name[0] >= '0' && e->d_name[0] <= '9') t.push_back(std::atoi(e->d_name));
      closedir(d);
    }
    return t;
  }
};

// The line: each stage's count, mean and worst time, and its share of one core over `seconds`; then resets them.
inline std::string report(double seconds) {
  std::string s;
  for (int i = 0; i < kStages; i++) {
    Cell &c = g_cells[i];
    const uint64_t n = c.count.exchange(0), tot = c.total_us.exchange(0), worst = c.worst_us.exchange(0);
    if (!n) continue;
    char b[128];
    std::snprintf(b, sizeof b, "%s%s %llux mean %.2f worst %.1f ms %.0f%%", s.empty() ? "" : "; ", kNames[i], (unsigned long long)n,
                  tot / 1000.0 / double(n), worst / 1000.0, tot / 1e6 / seconds * 100);
    s += b;
  }
  const uint64_t d = g_drops.exchange(0), l = g_lost_banks.exchange(0);
  if (d || l) s += "; sample chunks dropped " + std::to_string(d) + ", banks lost " + std::to_string(l);
  return s;
}

}  // namespace perf
