// fpvDROID screen: the camera loop test (Developer options: Latency test). The whole screen is black or white, and
// the FPV camera looks at it. A trip is from a change of colour going up to the present that first has a part of the
// picture showing it: from the screen through the camera, the VTX, the adapter, the decoder and the strips on to the
// screen again. That is the delay from the camera to the screen, glass to glass: the one trip through the display is
// the screen's showing of the colour the camera saw, where a glass-to-glass figure has the showing of what the camera
// saw. Nothing outside the phone measures it, and the camera need not be focused: a whole screen of black or white is
// seen through a blur.
//
// Once seen, the colour changes again after a random wait of up to kSpreadS, a field or more. Turned at once, the
// loop fell into step with the camera's scan down its picture (Pixel 9a, NTSC, the phone a part of the camera's view):
// a turn while the scan was over the phone was seen in ~4.5 ms, and the next waited ~12 ms for the scan to come round
// again, every pair a field. The wait sets each change at a random point of the scan, as anything the camera sees
// happens, so that the trips average over it.
//
// What is seen is judged cell by cell (kCols a row, each row of the picture): each against the darkest and lightest it
// has been itself. Judged against the darkest and lightest of the whole picture, a part that showed only what is around
// the phone, darker than its black, was taken for black as soon as the screen turned black: 5 % of the trips took
// 0.2 ms (Pixel 9a). A cell outside the phone hardly changes, and counts for nothing.
//
// Render thread only, but for take_json (under the screen's lock, with its own here).
#pragma once
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace kp {

class LoopTest {
public:
  static constexpr int kCols = 16;          // cells a row of the picture
  static constexpr float kMinRange = 24;    // a cell's white and black this far apart (of 255), or it sees neither ...
  static constexpr int kMinCells = 4;       // ... and of the part's cells, so many that do, or it sees nothing
  static constexpr float kDrift = 0.01f;    // a cell's darkest and lightest creep back toward it so much each time
  static constexpr double kGiveUpS = 0.5;   // the colour not seen so long: it changes anyway (not a trip)
  static constexpr double kSpreadS = 0.02;  // seen: the next change after a random wait of up to this (a PAL field)
  static constexpr size_t kMost = 20000;    // trips kept until the next take_json

  // From nothing: the screen black, nothing seen yet.
  void start() {
    _white = _changing = _seen = false;
    _t_up = _due = 0;
    _up = false;
    _lo.clear(), _hi.clear();
    _range = 0;
    std::lock_guard<std::mutex> l(_m);
    _ms.clear();
    _forced_n = 0;
  }

  // Rows [y0, y0 + n) of the picture new to the screen: each row's kCols cells' mean brightness (0..255), row y0's
  // first (n * kCols of them). Now: steady clock, s.
  void saw(const float *cells, int y0, int n, double now) {
    if (y0 < 0 || n <= 0) return;
    const size_t need = static_cast<size_t>(y0 + n) * kCols;
    if (_lo.size() < need) _lo.resize(need, 1.f), _hi.resize(need, 0.f);
    int counted = 0;
    float level = 0, widest = 0;
    for (int i = 0; i < n * kCols; i++) {
      const float v = cells[i];
      float &lo = _lo[static_cast<size_t>(y0) * kCols + i], &hi = _hi[static_cast<size_t>(y0) * kCols + i];
      if (lo > hi) lo = hi = v;
      lo = v < lo ? v : lo + (v - lo) * kDrift;
      hi = v > hi ? v : hi + (v - hi) * kDrift;
      const float range = hi - lo;
      widest = std::max(widest, range);
      if (range < kMinRange) continue;
      counted++;
      level += (v - lo) / range;
    }
    if (widest > _range.load(std::memory_order_relaxed)) _range.store(widest, std::memory_order_relaxed);
    if (_changing || _seen || _due > 0) return idle(now);  // this colour's trip is over, or it is not up yet
    if (counted >= kMinCells && (_white ? level > 0.6f * counted : level < 0.4f * counted)) {
      _seen = true;  // the trip ends with the present that has this part
      _due = now + kSpreadS * static_cast<double>(_rand() % 10000) / 10000.0;
      return;
    }
    idle(now);
  }
  // Now, with nothing new to see: the change that is due, or one forced where the colour has not been seen too long
  // (the camera looked away).
  void idle(double now) {
    if (_changing) return;
    if (_due > 0) {
      if (now >= _due) change(false);
    } else if (!_up || now - _t_up > kGiveUpS) {
      change(true);
    }
  }

  // The colour to draw.
  bool white() const { return _white; }
  // A present with white() went up at t (steady clock, s; as the screen times its presents).
  void presented(double t) {
    if (_seen) {
      _seen = false;
      std::lock_guard<std::mutex> l(_m);
      if (_ms.size() < kMost) _ms.push_back(static_cast<float>((t - _t_up) * 1e3));
    }
    if (!_changing) return;
    _changing = false;
    _t_up = t;
    _up = true;
  }

  // The trips since the last call (ms), and how many changes were forced meanwhile, as JSON:
  // {"forced":n,"range":r,"ms":[...]}. Any thread.
  std::string take_json() {
    std::vector<float> ms;
    int forced;
    {
      std::lock_guard<std::mutex> l(_m);
      std::swap(ms, _ms);
      forced = std::exchange(_forced_n, 0);
    }
    const float range = _range.exchange(0, std::memory_order_relaxed);  // (the widest cell since the last call)
    std::string s = "{\"forced\":" + std::to_string(forced) + ",\"range\":" + std::to_string(std::max(0.f, range)) +
                    ",\"ms\":[";
    char b[24];
    for (size_t i = 0; i < ms.size(); i++) {
      std::snprintf(b, sizeof b, "%s%.2f", i ? "," : "", ms[i]);
      s += b;
    }
    return s + "]}";
  }

private:
  void change(bool forced) {
    _white = !_white;
    _changing = true;
    _due = 0;
    if (forced) {
      std::lock_guard<std::mutex> l(_m);
      _forced_n++;
    }
  }

  std::mutex _m;  // _ms, _forced_n
  bool _white = false;
  bool _changing = false;  // the colour changed, and has not gone up yet
  bool _seen = false;      // the colour up was seen, and the present that has it is still to come
  double _t_up = 0;        // when the colour now drawn went up ...
  bool _up = false;        // ... if one has
  double _due = 0;         // seen: when it changes (0: not seen yet)
  std::minstd_rand _rand{12345};
  std::vector<float> _lo, _hi;   // each cell's darkest and lightest lately (lo > hi: none yet) ...
  std::atomic<float> _range{0};  // ... and the widest apart since the last take_json
  std::vector<float> _ms;
  int _forced_n = 0;
};

}  // namespace kp
