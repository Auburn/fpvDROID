// fpvDROID radio: the stream test's count: how much of the adapter's stream reaches the app.
#pragma once
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

#include "bank_order.h"
#include "fallback_policy.h"

namespace kp {

// A test runs for so many seconds from its first bank on, and is fed every bank that comes. What it says is lost: the
// banks missing in the stream's numbers, the quarters of a bank that came without their samples (BankHoles), and what a
// stream that started over would have brought meanwhile, by the clock. A time is the steady clock's, ms. Plain rules, no
// adapter in it and no lock, so that a test can put a phone's losses through it (tests/radio_tests.cpp).
class StreamTest {
 public:
  // What the receiver (wsdr::RxStatus) and the app have counted since the adapter was opened.
  struct Counts {
    uint64_t stale = 0, holed = 0, unwedged = 0, restarts = 0, port_resets = 0;
  };

  // Asked for now, with the counts as they are by then.
  void start(double fs, double seconds, const Counts &so_far, int64_t t_ms);
  double fs() const { return _fs; }
  void tuned() { _tuned = true; }  // the radio is at its rate now (it counts from its first bank there)
  // The bank numbered seq of run gen has come, that many quarters of it holes. reset: its run is a new one because Android
  // reset the adapter's USB port, which says nothing of the rate (FallbackPolicy). passed_over: so many of those missing
  // before it did come, but the app was behind and had no room for them: a slow phone's, and none of what is said lost.
  // True: the time is up.
  bool bank(uint64_t seq, uint32_t gen, int quarters, bool reset, int64_t t_ms, uint32_t passed_over = 0);

  double seconds() const { return static_cast<double>(_last_ms - _t0_ms) / 1000; }  // from the first bank to the last
  uint64_t banks() const { return _banks; }
  uint64_t expected() const;  // so many in those seconds
  double lost() const { return _lost; }        // banks
  double reset_lost() const { return _reset_lost; }  // ... those of them that port resets cost
  int bad_seconds() const;  // those with a whole bank or more lost
  // When a watch at 40 MS/s on Auto would have gone to 20 (FallbackPolicy's rule), s after the first bank; -1: not.
  double auto_leaves_s() const { return _leaves_ms < 0 ? -1 : static_cast<double>(_leaves_ms) / 1000; }
  // For the status ("test") and the log, as of t_ms. usb_core: the core that serves the USB (-1: not known).
  std::string json(const Counts &now, int64_t t_ms, int usb_core, bool done) const;

 private:
  void lose(double banks, int64_t from_ms, int64_t to_ms);  // between those times after the first bank

  double _fs = 0;
  bool _tuned = false;
  int64_t _for_ms = 0, _asked_ms = 0, _t0_ms = 0, _last_ms = 0;
  BankOrder _order;
  Counts _before;
  uint64_t _banks = 0;
  uint64_t _gaps = 0, _missing = 0;  // holes in the banks' numbers, and the banks lost in them
  uint64_t _passed_over = 0;         // ... and those the app had no room for, which are not
  uint64_t _runs = 0;                // the stream's
  int64_t _longest_ms = 0;           // the longest time without a bank
  double _lost = 0, _reset_lost = 0;  // banks
  std::vector<float> _lost_in;       // ... in each second
  LostBlocksRule _spells;            // Auto's rule on the banks missing, asked every FallbackPolicy::kPollMs ...
  int64_t _poll_ms = 0;
  std::deque<int64_t> _restarts;     // ... and when the stream started over, for its rule on that
  int64_t _grace_ms = 0;  // before this neither counts
  int64_t _leaves_ms = -1;
};

}  // namespace kp
