// SPDX-License-Identifier: GPL-2.0-or-later
//
// Which rate (MCS) and width the air unit is asked for. The receiver chooses: a rate by the headers of its replies
// (header.h), a width by a radio command (packet.h). Told by how many half bursts fail and by the passes the error
// correction needs, which grow long before anything fails. Plain logic with no clock or I/O (tests/switching_tests.cpp).
// The thresholds are those found to work by bkleiner/tinkerglass-mod-fpvos; on this receiver's decoder they are NOT
// MEASURED yet.
#pragma once
#include <algorithm>
#include <cstdint>

namespace fpvos {

inline constexpr int kSteps = 6;
inline constexpr int kStepMcs[kSteps] = {0, 3, 5, 6, 8, 10};
inline int step_of(int mcs) {
  for (int i = 0; i < kSteps; i++)
    if (kStepMcs[i] == mcs) return i;
  return -1;
}

// What has come in so far (the counts only go up), by the rate it came at.
struct LinkCounts {
  uint64_t halves[kSteps] = {}, bad[kSteps] = {};
  uint64_t turns[kSteps] = {};  // decoder passes a code word, in hundredths, summed over the half bursts
  uint64_t wide = 0;            // of all the half bursts, those 20 MHz wide
};

class Switching {
public:
  // most: the widest link allowed, MHz (5 or 20).
  void reset(int most) {
    const int keep = _asked_width_count;
    *this = Switching();
    _most = most, _asked_width_count = keep;
  }

  // About every 50 ms. linked: the air unit has taken us and video is expected.
  // The answer: the width to ask for now (5 or 20), or 0.
  int step(int64_t ms, const LinkCounts &c, bool linked) {
    uint64_t dn[kSteps], db[kSteps], dt[kSteps], n = 0, bad = 0, most = 0;
    int came = -1;
    for (int i = 0; i < kSteps; i++) {
      dn[i] = c.halves[i] - _seen.halves[i], db[i] = c.bad[i] - _seen.bad[i], dt[i] = c.turns[i] - _seen.turns[i];
      n += dn[i], bad += db[i];
      if (dn[i] > most) most = dn[i], came = i;
    }
    if (c.wide != _seen.wide) _wide_at = ms;
    _seen = c;
    if (came >= 0) _received = came, _block_at = ms;
    if (!linked) {  // a login begins at 5 MHz
      if (_want20) back(ms);
      _owed = false, _target = -1, _linked = false;
      return 0;
    }
    if (!_linked) _linked = true, _fine = _block_at = _since = ms, window(ms);
    const bool heard20 = ms - _wide_at < 200;
    if (_target < 0) {
      if (_received < 0) return 0;
      go(_received, ms);
    }
    width(ms, dn, db, dt, n, bad, heard20);
    // (while the width is changing, what is lost says nothing about the rate)
    if (_waits || heard20 != _want20) window(ms), _fine = _block_at = ms;
    else rate(ms, dn, db, dt, n, bad);
    if (_target >= 0 && _received != _target && ms - _ask_at >= kAskMs) _ask_at = ms, _asks++;
    if (_received == _target) _asks = 0;
    // the width: asked until it is there
    const bool wanting = _want20 ? !heard20 : (_owed || heard20);
    if (!wanting || _most < 20) return 0;
    // (unanswered, and the other width not heard: each ask waits twice as long, to 16 s; each one is built anew)
    const bool first = ms - _width_from < 2000;
    if (ms - _width_at < (first ? kAskMs : heard20 ? 1000 : _gap)) return 0;
    if (!first) _gap = std::min<int64_t>(2 * _gap, 16000);
    _width_at = ms, _asked_width_count++;
    return _want20 ? 20 : 5;
  }

  int mcs() const { return _target < 0 ? -1 : kStepMcs[_target]; }
  // The rate is being asked for right now (the first few replies of a request); else it is confirmed.
  bool asking(int64_t ms) const { return _target >= 0 && _received != _target && ms - _ask_at < 18; }
  bool wants20() const { return _want20; }
  int width_asks() const { return _asked_width_count; }

private:
  static constexpr int64_t kAskMs = 250;
  static constexpr int kMcs6 = 3, kMcs8 = 4;
  // passes a code word (hundredths) up to which there is enough for the next rate, with 1 dB to spare
  static constexpr uint64_t kUp[kSteps] = {170, 185, 110, 170, 90, 0};

  int lowest() const { return _want20 ? kMcs6 : 0; }  // (20 MHz: this receiver reads MCS 6 and 8 there)
  int top() const { return _want20 ? kMcs8 : kSteps - 1; }

  void window(int64_t ms) { _n = _bad = _turns = 0, _up_n = _up_bad = _up_turns = 0, _up_at = _down_at = ms, _down_n = _down_bad = 0; }
  void go(int to, int64_t ms) {
    _target = std::clamp(to, lowest(), top());
    _asks = 0, _ask_at = ms - kAskMs, _since = ms, _n = _bad = _turns = 0, _climbed = false;
  }
  void block(int i, int64_t ms) {
    _climbed_soon[i] = i == _target && _climbed && ms - _since < 800;  // failed right after the step up
    _block_ms[i] = !_block_ms[i] ? 1000 : std::min<int64_t>(_block_ms[i] * 2, 32000);
    _until[i] = ms + _block_ms[i];
  }
  void back(int64_t ms) {  // to 5 MHz, and the width not tried again for a while
    _wblock_ms = !_wblock_ms || ms >= _wuntil + 60000 ? 2000 : std::min<int64_t>(_wblock_ms * 2, 32000);
    _wuntil = ms + _wblock_ms;
    _want20 = _waits = false, _owed = true, _owed_right = 0, _width_from = ms, _width_at = ms - kAskMs, _gap = 1000;
    go(2, ms), window(ms);
  }

  void width(int64_t ms, const uint64_t *dn, const uint64_t *db, const uint64_t *dt, uint64_t n, uint64_t bad, bool heard20) {
    if (_most < 20) return;
    if (!_want20) {
      if (_owed && !heard20) {  // until faster ones have come right at 5 MHz
        for (int i = 1; i < kSteps; i++) _owed_right += dn[i] - db[i];
        if (_owed_right >= 8) _owed = false;
      }
      _up_n += n, _up_bad += bad;
      for (int i = 0; i < kSteps; i++) _up_turns += dt[i];
      if (ms - _up_at < 1000) return;
      // enough for 20 MHz: MCS 6 and more holds, with room
      const uint64_t room = _received == kMcs6 ? 200 : _received == kMcs8 ? 240 : ~0ull;
      const bool good = _received >= kMcs6 && _up_n >= 32 && 200 * _up_bad <= _up_n && (room == ~0ull || _up_turns <= room * _up_n);
      _up_n = _up_bad = _up_turns = 0, _up_at = ms;
      if (good && ms >= _wuntil) {
        _want20 = _waits = true, _owed = false, _since = ms, _width_from = ms, _width_at = ms - kAskMs, _gap = 1000;
        go(kMcs6, ms);
      }
      return;
    }
    if (_waits) {
      if (heard20) _waits = false, window(ms), _wide_fine = ms;
      else if (ms - _since >= 3000) back(ms);
      return;
    }
    if (ms - _wide_at >= 1000) return back(ms);
    _down_n += n, _down_bad += bad;
    if (ms - _down_at >= 200 && _down_n >= 32) {
      if (2 * _down_bad <= _down_n) _wide_fine = ms;
      const bool much = 8 * _down_bad > _down_n;
      _down_n = _down_bad = 0, _down_at = ms;
      // too much at the lowest rate read there, or most of it lost for a second
      if ((much && _target == kMcs6) || ms - _wide_fine >= 1000) back(ms);
    }
  }

  void rate(int64_t ms, const uint64_t *dn, const uint64_t *db, const uint64_t *dt, uint64_t n, uint64_t bad) {
    const int t = _target;
    if (t > top()) return go(top(), ms);
    if (t < lowest()) return go(lowest(), ms);
    if (n && 4 * bad < 3 * n) _fine = ms;
    const int lower = std::max(t - 1, lowest());
    if (!_want20 && ms - _block_at > 300) {  // silence
      _block_at = _fine = ms;
      if (t > lower) block(t, ms), go(lower, ms);
      return;
    }
    if (!_want20 && t > 1 && ms - _fine >= 150) return block(t, ms), go(1, ms);  // nearly all lost: MCS 3 at once
    if (n != dn[t]) {  // another rate is still coming: nothing to judge
      _n = _bad = _turns = 0;
      if (_asks >= 8 && _received >= 0 && _received < t) block(t, ms), go(_received, ms);
      return;
    }
    _n += dn[t], _bad += db[t], _turns += dt[t];
    const bool full = _n >= 64;
    if (_n < 24 || (!full && 8 * _bad <= _n)) return;
    if (8 * _bad > _n || _bad > 1) {
      if (t > lower) block(t, ms), go(lower, ms);
      else _n = _bad = _turns = 0;
      return;
    }
    const uint64_t took = _turns, most = kUp[t] * _n;
    const bool good = !_bad && took <= most, plenty = 2 * took <= most;
    if (ms - _since >= 2000) _block_ms[t] = 0;  // it holds
    _n = _bad = _turns = 0;
    const int up = t + 1;
    if (!good || up > top() || ms - _since < 300) return;
    // (with half the passes, what went wrong before was a gap in the signal: not waited for)
    const int64_t until = plenty && !_climbed_soon[up] ? _until[up] - _block_ms[up] : _until[up];
    if (ms < until) return;
    go(up, ms), _climbed = true;
  }

  int _most = 5;
  LinkCounts _seen;
  bool _linked = false, _want20 = false, _waits = false, _owed = false, _climbed = false;
  bool _climbed_soon[kSteps] = {};
  int _target = -1, _received = -1, _asks = 0, _asked_width_count = 0;
  int64_t _ask_at = 0, _since = 0, _block_at = 0, _fine = 0, _wide_at = -10000, _wide_fine = 0;
  int64_t _until[kSteps] = {}, _block_ms[kSteps] = {}, _wuntil = 0, _wblock_ms = 0, _width_at = 0, _width_from = 0;
  int64_t _up_at = 0, _down_at = 0, _gap = 1000;
  uint64_t _n = 0, _bad = 0, _turns = 0, _up_n = 0, _up_bad = 0, _up_turns = 0, _down_n = 0, _down_bad = 0, _owed_right = 0;
};

}  // namespace fpvos
