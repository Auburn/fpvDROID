// fpvDROID desktop: presents and the refreshes of a screen that keeps an even beat: when a present is best made, and
// when the scan comes by. Times on the steady clock, s.
#pragma once
#include <algorithm>
#include <cmath>

namespace kp::desk {

struct Refreshes {
  double at = 0, period = 0;  // one of them, and the time between two (0: not known)
  bool known() const { return at > 0 && period > 0.001; }
  double after(double t) const { return at + std::ceil((t - at) / period) * period; }  // the first at t or later
};

// How long before a refresh the presents for it are begun: the drawing of what has come since the last ones has to be
// done by then. MEASURED, a whole new picture on a 2560 x 1440 window, by a Ryzen's small GPU with the CPU fully busy:
// 3 ms. Never more than half of the time there is.
constexpr double kBeforeRefresh = 0.004;

// Where what is there at a refresh is what goes up: when should a present that has something new be made, for it to
// miss none and bring what came last as well? Not before the last moments ahead of a refresh, and in those at once:
// what is presented in between waits all the same. one_each: a refresh takes one present (Vsync on), and the last one
// was made at `presented`: where that gave the coming refresh its own, the one after it is next.
// Never sooner than now; 0: not known, so now.
inline double next_present(const Refreshes &r, double now, double presented, bool one_each) {
  if (!r.known()) return 0;
  double refresh = r.after(now);
  if (one_each && presented > refresh - r.period) refresh += r.period;
  return std::max(now, refresh - std::min(kBeforeRefresh, r.period / 2));
}

// When the scan next comes to `row` of the screen (0: its top, 1: its bottom), from t on. (The pause between two scans,
// a few lines in a hundred, is left out.)
inline double scan_at(const Refreshes &r, double t, double row) {
  return r.after(t - row * r.period) + row * r.period;
}

}  // namespace kp::desk
