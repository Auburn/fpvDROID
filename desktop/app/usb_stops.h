// fpvDROID desktop: the USB link standing still for a picture or more: when, and for how long. It names nobody, but the user
// may know what was started just then.
//
// By what the radio says at each poll: the blocks that came, those its stream gave up on, and its restarts. Only stops that
// nobody asked for: not what a retune takes, or an adapter opened anew.
//
// Pauses that follow each other are one stop, as long as what they lost: MEASURED on a PC, once, 21 of them within 1.5 s, of
// 1 to 37 ms, took 0.4 s in all. Where more than kCameMs of blocks came between them, it is no stop, but a link that loses
// data (UsbLoss).
// MEASURED on that PC's adapter, with the app's threads made to stand still for 45, 100, 300 and 700 ms: 14, 69, 270 and 671
// ms were lost, for some 30 ms wait in the reads that are posted. The count of the lost came with the first block after each,
// and no restart.
#pragma once
#include <cstdint>
#include <optional>
#include <utility>

#include "radio_status.h"
#include "rate_check.h"

namespace kp::desk {

class UsbStops {
public:
  static constexpr double kLeastMs = RateCheck::kOnePictureMs;
  static constexpr int64_t kApartMs = 200;     // polls closer than that are one: the blocks come in bunches
  static constexpr int64_t kQuietMs = 1000;    // it is over once the blocks have come as they should for so long
  static constexpr double kCameMs = 3000;
  static constexpr int64_t kNotThereMs = 10'000;  // no poll for so long: the computer slept

  struct Stop {
    int64_t at_ms = 0;     // when it began
    double ms = 0;         // how much of the stream it took
    int64_t restarts = 0;  // ... with so many new starts of it
  };

  // The radio is told to begin anew, or does something else than to watch: what stops now was asked for.
  void begin() { _last.reset(); }
  // Once a status poll of a watch: a stop that has just ended.
  std::optional<Stop> update(const RadioStatus &st, int64_t now_ms) {
    const Look now{now_ms, st.banks, st.stream_dropped, st.restarts, st.watch_hz, st.watch_msps, st.hdzero};
    if (st.watch_msps <= 0 || st.banks < 0) return begin(), std::nullopt;
    if (!_last || !now.goes_on_from(*_last)) {
      _last = _earlier = _before = now, _began_at = _bad_at = now_ms, _asked_for = true;
      return std::nullopt;
    }
    const double passed = static_cast<double>(now_ms - _last->at_ms), block = 8.192 / st.watch_msps;  // ms
    if (passed < kApartMs) return std::nullopt;
    const Look last = *std::exchange(_last, now), earlier = *std::exchange(_earlier, last);
    const double came = static_cast<double>(now.came - last.came) * block,
                 lost = static_cast<double>(now.lost - last.lost) * block;
    if (now.restarts > last.restarts || came < 0.9 * passed || lost > 0.1 * passed) {
      // (the poll before may have had the beginning of it already, less than was to be seen there)
      if (!_before) _before = earlier, _began_at = last.at_ms, _lost_ms = 0;
      _lost_ms += lost;
      _came_ms = static_cast<double>(now.came - _before->came) * block;
      _bad_at = now_ms;
      return std::nullopt;
    }
    if (!_before || now_ms - _bad_at < kQuietMs) return std::nullopt;
    const Look before = *std::exchange(_before, std::nullopt);
    Stop s{_began_at, _lost_ms, now.restarts - before.restarts};
    // (what a new start costs is not in the count of the lost)
    if (s.restarts > 0)
      s.ms = static_cast<double>(now_ms - before.at_ms) - static_cast<double>(now.came - before.came) * block;
    if (std::exchange(_asked_for, false) || s.ms < kLeastMs || _came_ms > kCameMs) return std::nullopt;
    return s;
  }

private:
  struct Look {
    int64_t at_ms, came, lost, restarts;
    double hz, msps;
    bool hdzero;
    // the same watch, of the same open adapter
    bool goes_on_from(const Look &o) const {
      return hz == o.hz && msps == o.msps && hdzero == o.hdzero && came >= o.came && lost >= o.lost &&
             restarts >= o.restarts && at_ms - o.at_ms <= kNotThereMs;
    }
  };
  std::optional<Look> _last, _earlier;
  std::optional<Look> _before;         // a stop is under way: a poll before it
  int64_t _began_at = 0, _bad_at = 0;  // ... the last poll before it, and the last that was part of it
  double _lost_ms = 0, _came_ms = 0;   // ... and what was lost, and came, up to that one
  bool _asked_for = false;
};

}  // namespace kp::desk
