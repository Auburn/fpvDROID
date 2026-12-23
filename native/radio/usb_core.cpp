// fpvDROID radio: the USB's core. See usb_core.h.
#include "usb_core.h"

#include <algorithm>
#include <atomic>
#include <chrono>

#if defined(__linux__)
#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>
#include <unistd.h>
#endif

#include "log.h"

namespace kp {

namespace {
std::atomic<int> g_core{-1};

constexpr float kLeast = 0.15f;  // of its time a core has to lose ...
constexpr float kClear = 1.5f;   // ... and so many times what the next one does
}  // namespace

int usb_core() { return g_core.load(std::memory_order_relaxed); }

int most_interrupted(const std::vector<float> &taken) {
  if (taken.empty()) return -1;
  const auto most = std::max_element(taken.begin(), taken.end());
  float next = 0;
  for (auto t = taken.begin(); t != taken.end(); ++t)
    if (t != most) next = std::max(next, *t);
  return *most >= kLeast && *most >= kClear * next ? static_cast<int>(most - taken.begin()) : -1;
}

#if defined(__linux__)

namespace {
constexpr float kStill = 0.1f;            // the core found is it still while it loses this much
constexpr int kFirstMs = 300;             // from the start to the first look: the stream is up
constexpr int kAgainMs = 200;             // from a look at all the cores to the one that has to agree with it
constexpr int kEveryMs = 5000;            // from then on
constexpr double kLookS = 0.003;          // a core is looked at for so long ...
constexpr double kMostS = 0.03;           // ... or, where other threads keep it busy, till then
constexpr double kEnoughS = 0.0003;       // less than this says nothing
constexpr double kInterruptS = 1.5e-6;    // from one reading of the clock to the next: more is no reading's own time

double now_s() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

long times_taken_off() {
  rusage ru;
  return getrusage(RUSAGE_THREAD, &ru) == 0 ? ru.ru_nivcsw + ru.ru_nvcsw : -1;
}

// The calling thread on any core.
void on_any_core() {
  cpu_set_t all;
  CPU_ZERO(&all);
  for (int c = 0; c < CPU_SETSIZE; c++) CPU_SET(c, &all);
  sched_setaffinity(0, sizeof all, &all);
}

// The calling thread put on that core for a look: the share of it that interrupts took. Below 0: the OS keeps the app
// off that core (asleep, or not in the app's group of cores), or other threads left no time to look.
float taken_of(int cpu) {
  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(cpu, &set);
  if (sched_setaffinity(0, sizeof set, &set) != 0) return -1;
  double own = 0, taken = 0;
  long off = times_taken_off();
  const double begin = now_s();
  for (double last = begin; own + taken < kLookS && last - begin < kMostS;) {
    const double t = now_s(), d = t - last;
    last = t;
    if (d < kInterruptS) {
      own += d;
      continue;
    }
    // (stood still: for an interrupt, or for another thread, which is no matter here)
    const long n = times_taken_off();
    if (n == off) taken += d;
    off = n;
    last = now_s();
  }
  on_any_core();
  return own + taken < kEnoughS ? -1 : static_cast<float>(taken / (own + taken));
}

// Whether a thread of this process that has the lowest priority may be given a normal one again: the OS allows it only
// where threads may raise their priority (Android's apps; not a PC's programs).
bool may_come_back() {
  rlimit most{};
  return getrlimit(RLIMIT_NICE, &most) == 0 && most.rlim_cur >= 20;
}
}  // namespace

// The thread's priority is only ever set from outside it, here and in stop(): so once stop() has given it a normal one it
// has that to the end.
void UsbCore::start() {
  stop();
  _stop = false;
  _thread = std::thread([this] { loop(); });
  _tid.wait(0);
  const sched_param lowest{};
  if (may_come_back()) sched_setscheduler(_tid, SCHED_IDLE, &lowest);
}

void UsbCore::stop() {
  if (!_thread.joinable()) return;
  // (first of all: where others keep the cores busy, a thread of the lowest priority could be waited for long, for its end
  // and for the lock it may hold)
  const sched_param normal{};
  sched_setscheduler(_tid, SCHED_OTHER, &normal);
  {
    std::lock_guard<std::mutex> l(_m);
    _stop = true;
  }
  _cv.notify_all();
  _thread.join();
  _tid = 0;
}

bool UsbCore::wait(int ms) {
  std::unique_lock<std::mutex> l(_m);
  return !_cv.wait_for(l, std::chrono::milliseconds(ms), [this] { return _stop; });
}

std::vector<float> UsbCore::taken_of_all() {
  std::vector<float> taken;
  for (int c = 0, n = static_cast<int>(sysconf(_SC_NPROCESSORS_CONF)); c < n; c++) {
    if (!wait(0)) return {};
    taken.push_back(taken_of(c));
  }
  return taken;
}

void UsbCore::loop() {
  pthread_setname_np(pthread_self(), "usb core");
  _tid = static_cast<int>(gettid());
  _tid.notify_one();
  for (int ms = kFirstMs; wait(ms); ms = kEveryMs) {
    const int was = usb_core();
    if (was >= 0 && taken_of(was) >= kStill) continue;
    const std::vector<float> taken = taken_of_all();
    const int core = most_interrupted(taken);
    if (core < 0 || !wait(kAgainMs) || most_interrupted(taken_of_all()) != core || core == was) continue;
    g_core = core;
    float next = 0;
    for (size_t c = 0; c < taken.size(); c++)
      if (static_cast<int>(c) != core) next = std::max(next, taken[c]);
    KP_LOGI("radio: the phone serves the USB's interrupts on core %d: they take %.0f %% of it, of any other %.0f %% at most",
            core, 100 * taken[static_cast<size_t>(core)], 100 * next);
  }
}

#else
void UsbCore::start() {}
void UsbCore::stop() {}
bool UsbCore::wait(int) { return false; }
std::vector<float> UsbCore::taken_of_all() { return {}; }
void UsbCore::loop() {}
#endif

}  // namespace kp
