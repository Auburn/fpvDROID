// fpvDROID radio: the share of its time one of the radio's threads spends working, for the status.
#pragma once
#include <atomic>
#include <chrono>

#include "radio_clock.h"

namespace kp {

// Renewed about once a second, on the thread itself.
class Load {
public:
  explicit Load(std::atomic<double> &shown) : _shown(shown) {}
  void add(double busy_s) { _busy += busy_s; }
  // Once a second: the load renewed, and the seconds it was taken over (for whatever else the thread counts at that
  // pace). 0 otherwise.
  double second() {
    const double dt = span_s();
    if (dt < 1) return 0;
    _shown = _busy / dt;
    _busy = 0;
    _t0 = std::chrono::steady_clock::now();
    return dt;
  }
  double busy_s() const { return _busy; }  // of the span_s() since the load was last renewed
  double span_s() const { return since_s(_t0); }

private:
  std::atomic<double> &_shown;
  double _busy = 0;
  std::chrono::steady_clock::time_point _t0 = std::chrono::steady_clock::now();
};

}  // namespace kp
