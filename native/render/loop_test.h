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
// Nor does one that changes the wrong way round. The camera sets its exposure by the whole picture: as the phone turns
// white the rest of it darkens, and the other way round. Such a cell, still showing the colour before, looks as if it
// showed the one now up: 1 to 2 % of the trips with strips of 8 lines took under 4 ms (Pixel 9a). So each cell learns
// what it shows while the camera surely sees white and while it surely sees black (the colour up, once it is seen or
// has been up kSureS), and once it has, it counts only where the white is kMinRange lighter.
//
// Even so, at full brightness 1 to 7 % of the trips with strips of 8 lines read under 4 ms (Pixel 9a, 2027-01-01), in
// runs, where a trip otherwise took 5 ms at the least. The lines they were seen in were taken between 2 ms before the
// colour went up and 3 ms after: a part of a few cells, taken for the phone's, that noise pushed over the line. Two
// rules for that:
//  - Lines taken before the colour began to go up (the present that has it begun) cannot show it, whatever the camera:
//    such a part counts for nothing (saw's newest_t; where the lines' times are not known, it counts).
//  - A part that shows the colour up is only a candidate. The trip ends with the present that has it once the next part
//    that shows the phone agrees; one that does not, and the candidate was noise. The trip is still timed from the
//    candidate's present, so a real one is no longer for it.
//
// Render thread only, but for take_json (under the screen's lock, with its own here).
#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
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
  static constexpr float kLearn = 0.05f;    // what a cell shows with each colour: this much of each new look ...
  static constexpr uint8_t kLearned = 8;    // ... and, after so many looks at each, it is known
  static constexpr double kSureS = 0.1;     // a colour up so long is what the camera shows
  static constexpr double kGiveUpS = 0.5;   // the colour not seen so long: it changes anyway (not a trip)
  static constexpr double kSpreadS = 0.02;  // seen: the next change after a random wait of up to this (a PAL field)
  static constexpr size_t kMost = 20000;    // trips kept until the next take_json

  // From nothing: the screen black, nothing seen yet.
  void start() {
    _white = _changing = _seen = false;
    _cand = Cand::None;
    _t_up = _t_begun = _cand_t = _due = 0;
    _up = false;
    _lo.clear(), _hi.clear(), _mw.clear(), _mb.clear(), _nw.clear(), _nb.clear();
    _range = 0;
    std::lock_guard<std::mutex> l(_m);
    _ms.clear();
    _forced_n = 0;
  }

  // Rows [y0, y0 + n) of the picture new to the screen: each row's kCols cells' mean brightness (0..255), row y0's
  // first (n * kCols of them). Now: steady clock, s. newest_t: when the newest line of the look they came in was
  // taken (LineTimes, steady clock, s; 0: not known).
  void saw(const float *cells, int y0, int n, double now, double newest_t = 0) {
    if (y0 < 0 || n <= 0) return;
    const size_t at = static_cast<size_t>(y0) * kCols, need = at + static_cast<size_t>(n) * kCols;
    if (_lo.size() < need) {
      _lo.resize(need, 1.f), _hi.resize(need, 0.f), _mw.resize(need, 0.f), _mb.resize(need, 0.f);
      _nw.resize(need, 0), _nb.resize(need, 0);
    }
    int counted = 0;
    float level = 0, widest = 0;
    for (int i = 0; i < n * kCols; i++) {
      const float v = cells[i];
      const size_t k = at + i;
      float &lo = _lo[k], &hi = _hi[k];
      if (lo > hi) lo = hi = v;
      lo = v < lo ? v : lo + (v - lo) * kDrift;
      hi = v > hi ? v : hi + (v - hi) * kDrift;
      const float range = hi - lo;
      widest = std::max(widest, range);
      if (range < kMinRange) continue;
      if (_nw[k] >= kLearned && _nb[k] >= kLearned && _mw[k] - _mb[k] < kMinRange) continue;  // not the phone's
      counted++;
      level += (v - lo) / range;
    }
    if (widest > _range.load(std::memory_order_relaxed)) _range.store(widest, std::memory_order_relaxed);
    // a part that shows the phone, in lines taken once the colour up had begun to go up: does it show that colour?
    if (!_changing && !_seen && _due <= 0 && counted >= kMinCells && (newest_t <= 0 || newest_t >= _t_begun)) {
      if (!(_white ? level > 0.6f * counted : level < 0.4f * counted)) {
        _cand = Cand::None;  // no: a candidate before it was noise
      } else if (_cand == Cand::None) {
        _cand = Cand::Seen;  // yes, for the first time: the next such part decides
      } else {               // yes, again: the trip ends with the candidate's present
        if (_cand == Cand::Presented) {
          trip(_cand_t);
        } else {
          _seen = true;  // (the candidate's present is still to come: this part goes up with it)
        }
        _cand = Cand::None;
        _due = now + kSpreadS * static_cast<double>(_rand() % 10000) / 10000.0;
      }
    }
    // What the camera showed, where that is sure: the colour up, once it is seen or has been up kSureS. Not the one
    // before it, until the new one is seen: a cell the wrong way round that already shows the new colour shows what
    // the phone does with the old one, and the cells just above the phone, taken for it, came to be counted. After
    // the decision: the part that is seen shows the colour up. And not only once seen: where nothing is, the changes
    // are forced, and nothing would ever be learnt.
    if (_seen || _due > 0 || (_up && now - _t_up > kSureS)) {
      const bool sees_white = _white;
      for (int i = 0; i < n * kCols; i++) {
        const size_t k = at + i;
        float &m = sees_white ? _mw[k] : _mb[k];
        uint8_t &c = sees_white ? _nw[k] : _nb[k];
        m = c ? m + (cells[i] - m) * std::max(kLearn, 1.f / static_cast<float>(c + 1)) : cells[i];
        if (c < 255) c++;
      }
    }
    if (!_seen) idle(now);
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
  // A present with white() went up at t (steady clock, s; as the screen times its presents), begun (drawn from) at
  // begun (0: at t).
  void presented(double t, double begun = 0) {
    if (_seen) {
      _seen = false;
      trip(t);
    }
    if (_cand == Cand::Seen) {
      _cand = Cand::Presented;
      _cand_t = t;
    }
    if (!_changing) return;
    _changing = false;
    _t_up = t;
    _t_begun = begun > 0 ? std::min(begun, t) : t;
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
  enum class Cand : uint8_t { None, Seen, Presented };  // a part that showed the colour up: none, not yet up, up at _cand_t

  // A trip that ended with the present that went up at t.
  void trip(double t) {
    std::lock_guard<std::mutex> l(_m);
    if (_ms.size() < kMost) _ms.push_back(static_cast<float>((t - _t_up) * 1e3));
  }

  void change(bool forced) {
    _white = !_white;
    _changing = true;
    _cand = Cand::None;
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
  Cand _cand = Cand::None;  // a part that showed the colour up, the next one to decide ...
  double _cand_t = 0;       // ... its present (Cand::Presented)
  double _t_up = 0;        // when the colour now drawn went up ...
  double _t_begun = 0;     // ... its present begun
  bool _up = false;        // ... if one has
  double _due = 0;         // seen: when it changes (0: not seen yet)
  std::minstd_rand _rand{12345};
  std::vector<float> _mw, _mb;     // what each cell shows while the camera sees white, and black ...
  std::vector<uint8_t> _nw, _nb;  // ... from so many looks (to 255)
  std::vector<float> _lo, _hi;   // each cell's darkest and lightest lately (lo > hi: none yet) ...
  std::atomic<float> _range{0};  // ... and the widest apart since the last take_json
  std::vector<float> _ms;
  int _forced_n = 0;
};

}  // namespace kp
