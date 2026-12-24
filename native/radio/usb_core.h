// fpvDROID radio: the core on which the phone serves the USB controller's interrupts, found by trying.
#pragma once

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

namespace kp {

// At 40 MS/s the USB's interrupts, and what the kernel does in them, take most of the core they are served on: a
// thread that has to be on time and is put there stands still for milliseconds (so DrawingThreads keeps off it,
// thread_placement.h). Which core that is differs from phone to phone, some phones move it about, and an app may not ask
// (/proc/interrupts is closed to it). But it shows: a thread that does nothing but read the clock stands still for every
// interrupt of the core it is on, without having been taken off that core.
// MEASURED on an LG G7 (2026-12-23), looks of 1 to 3 ms at each core, the kernel's own count beside them: its core 1 had
// all of the USB's interrupts, 20 to 28 a ms, and lost 64 % of its time at 40 MS/s and 29 to 41 % at 20, the seven others
// 0 to 7 % and 0 to 20 %: the right one in 18 looks of 18.

// The rule, on numbers alone. taken: of a look at each core, the share that interrupts took (below 0: not looked at).
// The core that lost the most, where that is much and clearly more than any other did; else -1. (A core that loses less
// than that does a thread no harm.)
int most_interrupted(const std::vector<float> &taken);

// Looks for that core while the stream runs, on a thread of its own that any other goes before: soon after the start,
// and then every 5 s whether it is that one still. A look at the core already found takes 3 ms, one at all the cores 24 ms
// of an eight-core phone's: that each time while none stands out, which with a slow stream none may ever do (0.5 % of a
// core, of time that no other thread wants).
class UsbCore {
 public:
  UsbCore() = default;
  ~UsbCore() { stop(); }
  void start();  // the adapter streams: look for it, from nothing
  void stop();   // no more looks; what was found stays
  int core() const { return _core; }  // the core found last (-1: none since start()). For any thread.

 private:
  void loop();
  bool wait(int ms);                 // false: stop() was called
  std::vector<float> taken_of_all();  // a look at each core (none: stop() was called)

  std::mutex _m;
  std::condition_variable _cv;
  bool _stop = false;       // under _m
  std::atomic<int> _core{-1};
  std::atomic<int> _tid{0};  // the thread's number, once it runs
  std::thread _thread;
};

}  // namespace kp
