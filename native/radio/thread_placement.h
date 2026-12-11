// fpvDROID radio: how keenly, and on which cores, the OS runs the radio's own threads.
#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

namespace kp {

// Raise the calling thread's priority, to nice -10 (the USB stream thread must never miss a chip deadline; the DSP
// and decode threads must keep up). Best effort: logs what the OS allowed.
// The stream thread no higher than the other two: kepyur has it at nice -19 since its loaded Quest 3S missed the
// chip's deadlines, but a Pixel 8 Pro loses far more that way. MEASURED 2026-12-02, the worse of the two in four runs
// of four: at 40 MS/s 3000-5700 banks a minute dropped and 11 restarts in two minutes, where -10 dropped 2-280 with
// 0-2 restarts; at 20 MS/s 43-48 a minute against 0-2, with twice the C2H wedges.
// The thread also takes what as its name (the first 15 characters of it), so that top -H, simpleperf and /proc tell
// the radio's threads apart.
void boost_thread(const char *what);

// Keep the calling processing thread off the slowest cores: all but the slowest kind, on a chip with faster ones,
// so long as at least two are left. Left to itself, Android now and then runs a thread that is busy half the time
// on a little core (a Pixel 8 Pro's Cortex-A510s, about a third the speed of its A715s): the decode thread was
// there 7 % of its time, falling behind each time, and its queue overflowed in bursts with the thread at half
// load. on = false: left to the OS, and the log says so (Radio::set_fast_cores). Linux and Android only.
void keep_off_slow_cores(const char *what, bool on = true);

// For HDZero's front-end thread (kepyur's radio/cores.h), which no core but a phone's fastest runs with room to spare
// (dsp/hdz/README.md): the core with the highest top clock, -1 if none is readable; alone: whether no other core is as
// fast (a Quest 3S has four alike). Android resets a thread's affinity whenever it moves the app between cpusets, so a
// pin has to be put back, not set once: keep_on_core pins the calling thread to cpu unless it already is, alone, and
// says whether it changed anything; any_core undoes it.
int fastest_core(bool *alone = nullptr);
bool keep_on_core(int cpu);
void any_core();

// A chip's cores by name, from each core's capacity (the kernel's cpu_capacity, else its top clock):
//   fast     all but the slowest kind, where at least two are left: the cores keep_off_slow_cores keeps a thread on
//   fastest  the one core faster than all the others (a Pixel 8 Pro's cpu8); none where several are as fast (an LG
//            G7's four)
//   others   the fast cores but that one (all of them where there is no such one)
// Any other name, or a chip without slower and faster cores: none.
std::vector<int> cores_named(const std::vector<long> &capacity, std::string_view name);

// What the calling thread has cost since it started, by the OS's own count: its time on a core in its own code and
// in the kernel's (the sum is exact; the split is by the kernel's ticks), how often it gave its core up to wait
// (asleep in a poll(), or for a lock) and how often the core was taken from it; and the core it is on now with
// the clock that core runs at (0: not readable), since a share of a core means little without it.
// False where the OS does not say (not Linux).
struct ThreadCost {
  double user_s = 0, kernel_s = 0;
  uint64_t sleeps = 0, taken_off = 0;
  int cpu = -1;
  long khz = 0;
};
bool thread_cost(ThreadCost *out);

// The USB stream thread's own business, on that thread. Made at its first bank: its priority and name, and the cores
// it is kept on. Those are none, the thread is left to the OS, unless the debug switch KP_STREAM_CPUS (in the
// environment, read here) names some: fast, fastest or others (cores_named). tick(), with every bank: once a second
// it puts the thread back on its cores, should Android have taken it off them (it does whenever it moves the app
// between cpusets), and says what the thread has cost.
class StreamThread {
 public:
  StreamThread();
  // now_s: the steady clock. True when *out was filled.
  bool tick(double now_s, ThreadCost *out);

 private:
  std::vector<int> _cores;
  double _next_s = 0;
};

}  // namespace kp
