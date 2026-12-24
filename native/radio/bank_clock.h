// fpvDROID radio: when each of the adapter's banks was sampled, for the picture's delay on screen.
#pragma once
#include <algorithm>
#include <atomic>
#include <optional>

#include "receiver.h"
#include "stream88xx.h"

namespace kp {

// A bank's arrival says when it was sampled only where nothing held it up on the way. One that waited 9 ms for the
// phone (the USB's interrupts kept from their core, the stream thread not run) passed for 9 ms younger than it was,
// and its lines on screen with it: the delay read the same with a quarter of the strips late. The adapter's banks lie
// back to back, though, so the least delayed one of a run tells the others' times: wifi-sdr's CaptureClock, which
// has them in BankMeta::t_utc by the system's clock; here by the steady one, which is never set.
// The stream thread's, but for waits(), any thread's.
class BankClock {
 public:
  static constexpr double kLong = 4e-3;  // a wait worth counting, s: two strips and more

  // The bank that has just come is the first of a run of the stream (BankMeta::gen): before its last_sample().
  void new_run(const wsdr::BankMeta &m) {
    _run.emplace(bank_s(m), m.gapped);
    _late = 0;
  }
  // When the last sample of the bank that has just come was taken. now: the steady clock, s, as the result.
  double last_sample(double now, const wsdr::BankMeta &m) {
    const double t = _run->stamp(now, m.end_us, 0, m.gap) + bank_s(m);
    const double late = now - m.end_us * 1e-6 - t;
    if (late >= kLong && _late < kLong) _long++;
    _late = late;
    _worst = std::max(_worst.load(), static_cast<float>(late * 1e3));
    return t;
  }

  // What held banks up since the last call: how late the latest one came (ms), and how often one came kLong late
  // after one that had not.
  struct Waits {
    float worst_ms = 0;
    unsigned long_ones = 0;
  };
  Waits waits() { return {_worst.exchange(0), _long.exchange(0)}; }

 private:
  static double bank_s(const wsdr::BankMeta &m) { return wsdr::Stream8822b::kBankSamples / m.fs; }

  std::optional<wsdr::CaptureClock> _run;
  double _late = 0;  // the bank before's
  std::atomic<float> _worst{0};
  std::atomic<unsigned> _long{0};
};

}  // namespace kp
