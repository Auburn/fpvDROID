// fpvDROID screen: the camera loop test (Developer options: Latency test). The whole screen is black or white, and
// the FPV camera looks at it. As soon as a new part of the picture shows the colour the screen shows, the screen turns
// the other colour: the time from one change of colour going up to the next is one trip round the loop, from the
// screen through the camera, the VTX, the adapter, the decoder and the strips on to the screen again. That is the
// delay from the camera to the screen, glass to glass: the one trip through the display is the screen's showing of
// the colour the camera saw, where a glass-to-glass figure has the showing of what the camera saw. Nothing outside
// the phone measures it, and the camera need not be focused: a whole screen of black or white is seen through a blur.
//
// Render thread only, but for take_json (under the screen's lock, with its own here).
#pragma once
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace kp {

class LoopTest {
public:
  static constexpr float kMinRange = 24;   // white and black seen this far apart (of 255) at least, or it sees neither
  static constexpr float kDrift = 0.004f;  // the darkest and lightest seen each creep back toward each part so much
  static constexpr double kGiveUpS = 0.5;  // the colour not seen so long: it changes anyway (not a sample)
  static constexpr size_t kMost = 20000;   // samples kept until the next take_json

  // From nothing: the screen black, nothing seen yet.
  void start() {
    _white = _changing = _forced = false;
    _t_up = 0;
    _up = false;
    _lo = 1, _hi = 0;
    _range = 0;
    std::lock_guard<std::mutex> l(_m);
    _ms.clear();
    _forced_n = 0;
  }

  // A part of the picture new to the screen, its mean brightness (0..255), now (steady clock, s).
  void saw(float mean, double now) {
    if (_lo > _hi) _lo = _hi = mean;
    _lo = mean < _lo ? mean : _lo + (mean - _lo) * kDrift;
    _hi = mean > _hi ? mean : _hi + (mean - _hi) * kDrift;
    if (_changing) return;  // the last change has not gone up yet
    const float range = _hi - _lo;
    _range.store(range, std::memory_order_relaxed);
    const bool seen = range >= kMinRange && (_white ? mean > _lo + 0.6f * range : mean < _lo + 0.4f * range);
    if (seen) change(false);
    else if (!_up || now - _t_up > kGiveUpS) change(true);
  }
  // Nothing new to see, now: a screen that waits too long changes anyway (the camera looked away).
  void idle(double now) {
    if (!_changing && (!_up || now - _t_up > kGiveUpS)) change(true);
  }

  // The colour to draw.
  bool white() const { return _white; }
  // A present with white() went up at t (steady clock, s; as the screen times its presents).
  void presented(double t) {
    if (!_changing) return;
    _changing = false;
    if (!_forced && _up) {
      std::lock_guard<std::mutex> l(_m);
      if (_ms.size() < kMost) _ms.push_back(static_cast<float>((t - _t_up) * 1e3));
    }
    _t_up = t;
    _up = true;
  }

  // The trips round the loop since the last call (ms), and how many changes were forced meanwhile, as JSON:
  // {"forced":n,"range":r,"ms":[...]}. Any thread.
  std::string take_json() {
    std::vector<float> ms;
    int forced;
    float range;
    {
      std::lock_guard<std::mutex> l(_m);
      std::swap(ms, _ms);
      forced = std::exchange(_forced_n, 0);
    }
    range = _range.load(std::memory_order_relaxed);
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
    _forced = forced;
    if (forced) {
      std::lock_guard<std::mutex> l(_m);
      _forced_n++;
    }
  }

  std::mutex _m;  // _ms, _forced_n
  bool _white = false, _changing = false, _forced = false;
  double _t_up = 0;        // when the colour now drawn went up ...
  bool _up = false;        // ... if one has
  float _lo = 1, _hi = 0;  // the darkest and lightest parts seen lately (lo > hi: none yet) ...
  std::atomic<float> _range{0};  // ... and how far apart, for take_json
  std::vector<float> _ms;
  int _forced_n = 0;
};

}  // namespace kp
