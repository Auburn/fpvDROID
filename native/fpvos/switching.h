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

// Link profile (aligned with tinkerglass-mod-fpvos fpvos_rate.h & Open8030 bb_config).
enum LinkProfile { kProfileBalanced = 0, kProfileLowLatency = 1, kProfileQuality = 2 };

// What has come in so far (the counts only go up), by the rate it came at.
struct LinkCounts {
  uint64_t halves[kSteps] = {}, bad[kSteps] = {};
  uint64_t turns[kSteps] = {};  // decoder passes a code word, in hundredths, summed over the half bursts
  uint64_t wide = 0;            // of all the half bursts, those 20 MHz wide
  uint64_t wide40 = 0;          // of all the half bursts, those 40 MHz wide
};

class Switching {
public:
  // most: the widest link allowed, MHz (5, 20 or 40).
  void reset(int most) {
    const int keep = _asked_width_count;
    const int keep_profile = _profile;
    const int keep_max_mcs = _max_mcs;
    *this = Switching();
    _most = most, _asked_width_count = keep;
    _profile = keep_profile, _max_mcs = keep_max_mcs;
  }

  void set_profile(int profile) {
    _profile = profile == kProfileLowLatency ? kProfileLowLatency
             : profile == kProfileQuality    ? kProfileQuality
                                             : kProfileBalanced;
  }
  // -1: no limit; else 0, 3, 5, 6, 8, 10.
  void set_max_mcs(int mcs) { _max_mcs = mcs < 0 ? -1 : step_of(mcs); }
  int profile() const { return _profile; }

  // About every 50 ms. linked: the air unit has taken us and video is expected.
  // The answer: the width to ask for now (5, 20 or 40), or 0.
  int step(int64_t ms, const LinkCounts &c, bool linked) {
    uint64_t dn[kSteps], db[kSteps], dt[kSteps], n = 0, bad = 0, most = 0;
    int came = -1;
    for (int i = 0; i < kSteps; i++) {
      dn[i] = c.halves[i] - _seen.halves[i], db[i] = c.bad[i] - _seen.bad[i], dt[i] = c.turns[i] - _seen.turns[i];
      n += dn[i], bad += db[i];
      if (dn[i] > most) most = dn[i], came = i;
    }
    if (c.wide != _seen.wide) _wide_at = ms;
    if (c.wide40 != _seen.wide40) _wide40_at = ms;
    _seen = c;
    if (came >= 0) {
      _received = came, _block_at = ms;
      _refused &= ~(1u << came);
    }
    if (!linked) {  // a login begins at 5 MHz
      if (_want_mhz > 5) back(ms, 5);
      _owed = false, _target = -1, _linked = false;
      return 0;
    }
    if (!_linked) _linked = true, _fine = _block_at = _since = ms, window(ms);
    const int heard_mhz = (ms - _wide40_at < 200) ? 40 : (ms - _wide_at < 200) ? 20 : 5;
    if (_target < 0) {
      if (_received < 0) return 0;
      go(_received, ms);
    }
    width(ms, dn, db, dt, n, bad, heard_mhz);
    // (while the width is changing, what is lost says nothing about the rate)
    if (_waits || heard_mhz != _want_mhz) window(ms), _fine = _block_at = ms;
    else rate(ms, dn, db, dt, n, bad);
    if (_target >= 0 && _received != _target && ms - _ask_at >= kAskMs) _ask_at = ms, _asks++;
    if (_received == _target) _asks = 0;
    // the width: asked until it is there
    const bool wanting = _want_mhz > 5 ? (heard_mhz != _want_mhz) : (_owed || heard_mhz > 5);
    if (!wanting || _most < 20) return 0;
    // (unanswered, and the other width not heard: each ask waits twice as long, to 16 s; each one is built anew)
    const bool first = ms - _width_from < 2000;
    if (ms - _width_at < (first ? kAskMs : heard_mhz > 5 ? 1000 : _gap)) return 0;
    if (!first) _gap = std::min<int64_t>(2 * _gap, 16000);
    _width_at = ms, _asked_width_count++;
    return _want_mhz;
  }

  int mcs() const { return _target < 0 ? -1 : kStepMcs[_target]; }
  // The rate is being asked for right now (the first few replies of a request); else it is confirmed.
  bool asking(int64_t ms) const { return _target >= 0 && _received != _target && ms - _ask_at < 18; }
  bool wants20() const { return _want_mhz >= 20; }
  int wants_width() const { return _want_mhz; }
  int width_asks() const { return _asked_width_count; }

private:
  static constexpr int64_t kAskMs = 250;
  static constexpr int kMcs3 = 1, kMcs5 = 2, kMcs6 = 3, kMcs8 = 4;
  static constexpr int64_t kLowFirstMs = 10000, kLowMaxMs = 80000;
  static constexpr int64_t kWideFirstMs = 4000, kWideHoldsMs = 12000;
  static constexpr uint32_t kWideSpots = 3;
  static constexpr int64_t kWideSpotMs = 1500;
  // 40 MHz thresholds (tinkerglass-mod-fpvos fpvos_width.h)
  static constexpr uint64_t kUp40Passes = 50, kDown40Passes = 160;
  static constexpr int64_t kDipMs = 1200, kDipsMs = 5000;
  static constexpr uint32_t kDips = 3;
  // passes a code word (hundredths) up to which there is enough for the next rate, with 1 dB to spare
  static constexpr uint64_t kUp[kSteps] = {170, 185, 110, 170, 90, 0};

  bool is_wide() const { return _want_mhz >= 20; }
  bool can_widen20() const { return _most >= 20 && (_max_mcs < 0 || _max_mcs >= kMcs6); }
  bool can_widen40() const { return _most >= 40 && (_max_mcs < 0 || _max_mcs >= kMcs8); }
  int lowest() const { return is_wide() ? kMcs6 : 0; }  // (20/40 MHz: this receiver reads MCS 6 and 8 there)
  int top() const {
    const int hw = is_wide() ? kMcs8 : kSteps - 1;
    return _max_mcs >= 0 && _max_mcs < hw ? _max_mcs : hw;
  }
  int lower_of(int t) const {
    int to = t - 1;
    if (is_wide() && to == kMcs5) to--;
    return std::max(to, lowest());
  }
  int higher_of(int t) const {
    int to = t + 1;
    if (is_wide() && to == kMcs5) to++;
    return to;
  }

  void window(int64_t ms) {
    _n = _bad = _turns = 0, _up_n = _up_bad = _up_turns = 0, _up_at = _down_at = ms, _down_n = _down_bad = _down_turns = 0;
    _spots = 0;
  }
  void go(int to, int64_t ms) {
    _target = std::clamp(to, lowest(), top());
    _asks = 0, _ask_at = ms - kAskMs, _since = ms, _n = _bad = _turns = 0, _climbed = false, _spots = 0;
  }
  void block(int i, int64_t ms) {
    const bool low = _profile == kProfileLowLatency;
    const int64_t usual = is_wide() ? kWideFirstMs : 1000;
    const int64_t first = low && usual < kLowFirstMs ? kLowFirstMs : usual;
    const int64_t longest = low ? kLowMaxMs : 32000;
    _block_ms[i] = !_block_ms[i] ? first : std::min<int64_t>(_block_ms[i] * 2, longest);
    _until[i] = ms + _block_ms[i];
    if (i == _target && _climbed && ms - _since < 800) _soon[i] += _soon[i] < 4u ? 1u : 0u;
    else if (i == _target && _climbed) _soon[i] = 0u;
  }
  void clear_rate_blocks() {
    for (int i = 0; i < kSteps; i++) _until[i] = 0, _block_ms[i] = 0, _soon[i] = 0;
    _refused = 0;
  }
  void back(int64_t ms, int to_mhz) {  // step down to 20 or 5 MHz with backoff on the width left behind
    if (_want_mhz == 40) {
      _wblock40_ms = !_wblock40_ms || ms >= _wuntil40 + 60000 ? 2000 : std::min<int64_t>(_wblock40_ms * 2, 32000);
      _wuntil40 = ms + _wblock40_ms;
    } else if (_want_mhz == 20) {
      _wblock_ms = !_wblock_ms || ms >= _wuntil + 60000 ? 2000 : std::min<int64_t>(_wblock_ms * 2, 32000);
      _wuntil = ms + _wblock_ms;
    }
    _want_mhz = to_mhz;
    _waits = to_mhz > 5;
    _owed = to_mhz == 5;
    _owed_right = 0;
    _dip_t0 = 0, _dips = 0;
    _since = _width_from = ms, _width_at = ms - kAskMs, _gap = 1000;
    clear_rate_blocks();
    go(to_mhz == 20 ? kMcs6 : kMcs5, ms), window(ms);
  }

  bool record_dip(int64_t ms) {
    _dips = _dips && ms - _dip_last < kDipsMs ? _dips + 1u : 1u;
    _dip_t0 = _dip_last = ms;
    return _dips >= kDips;
  }

  void width(int64_t ms, const uint64_t *dn, const uint64_t *db, const uint64_t *dt, uint64_t n, uint64_t bad, int heard_mhz) {
    if (_most < 20) return;
    if (_want_mhz == 40 && !can_widen40()) return back(ms, can_widen20() ? 20 : 5);
    if (_want_mhz == 20 && !can_widen20()) return back(ms, 5);

    if (_want_mhz == 5) {
      if (_owed && heard_mhz == 5) {  // until faster ones have come right at 5 MHz
        for (int i = 1; i < kSteps; i++) _owed_right += dn[i] - db[i];
        if (_owed_right >= 8) _owed = false;
      }
      if (!can_widen20()) return;
      _up_n += n, _up_bad += bad;
      for (int i = 0; i < kSteps; i++) _up_turns += dt[i];
      if (ms - _up_at < 1000) return;
      // enough for 20 MHz: MCS 6 and more holds, with room (or MCS 5 with very low passes while moving)
      const uint64_t room = _received == kMcs5 ? 30 : _received == kMcs6 ? 200 : _received == kMcs8 ? 240 : ~0ull;
      const bool good = _received >= kMcs5 && _up_n >= 32 && 200 * _up_bad <= _up_n && (room == ~0ull || _up_turns <= room * _up_n);
      _up_n = _up_bad = _up_turns = 0, _up_at = ms;
      if (good && ms >= _wuntil) {
        _want_mhz = 20, _waits = true, _owed = false, _since = ms, _width_from = ms, _width_at = ms - kAskMs, _gap = 1000;
        clear_rate_blocks();
        go(kMcs6, ms);
      }
      return;
    }

    if (_waits) {
      if (heard_mhz == _want_mhz) _waits = false, window(ms), _wide_fine = ms, _dip_t0 = 0, _dips = 0;
      else if (ms - _since >= 3000) back(ms, _want_mhz == 40 && heard_mhz == 20 ? 20 : 5);
      return;
    }

    if (_want_mhz == 40) {
      if (ms - _wide40_at >= 1000) return back(ms, heard_mhz == 20 ? 20 : 5);
      // Dip protection (fpvos_width_leaves40)
      if (_received < kMcs6) return back(ms, 20);
      if (_received < kMcs8) {
        if (!_dip_t0 && record_dip(ms)) return back(ms, 20);
        if (ms - _dip_t0 >= kDipMs) return back(ms, 20);
      }
      _down_n += n, _down_bad += bad;
      for (int i = 0; i < kSteps; i++) _down_turns += dt[i];
      if (ms - _down_at >= 200 && _down_n >= 32) {
        if (2 * _down_bad <= _down_n) _wide_fine = ms;
        const bool much = 8 * _down_bad > _down_n;
        const bool heavy = _received == kMcs8 && _down_turns > kDown40Passes * _down_n;
        const bool leave = (much && _received < kMcs8) || ms - _wide_fine >= 1000 ||
                           ((much || heavy) && (!_down_bad || (_dip_t0 ? ms - _dip_t0 >= 400 : record_dip(ms))));
        if (!much && !heavy && _received >= kMcs8) _dip_t0 = 0;
        _down_n = _down_bad = _down_turns = 0, _down_at = ms;
        if (leave) return back(ms, 20);
      }
      return;
    }

    // _want_mhz == 20
    if (ms - _wide_at >= 1000) return back(ms, 5);
    _down_n += n, _down_bad += bad;
    if (ms - _down_at >= 200 && _down_n >= 32) {
      if (2 * _down_bad <= _down_n) _wide_fine = ms;
      const bool much = 8 * _down_bad > _down_n;
      _down_n = _down_bad = 0, _down_at = ms;
      if ((much && _target == kMcs6) || ms - _wide_fine >= 1000) return back(ms, 5);
    }
    // Check 20 -> 40 MHz step-up
    if (can_widen40()) {
      _up_n += n, _up_bad += bad;
      for (int i = 0; i < kSteps; i++) _up_turns += dt[i];
      if (ms - _up_at >= 1000) {
        const bool good = _received >= kMcs8 && _up_n >= 32 && 200 * _up_bad <= _up_n && _up_turns <= kUp40Passes * _up_n;
        _up_n = _up_bad = _up_turns = 0, _up_at = ms;
        if (good && ms >= _wuntil40) {
          _want_mhz = 40, _waits = true, _since = ms, _width_from = ms, _width_at = ms - kAskMs, _gap = 1000;
          _dip_t0 = 0, _dips = 0;
          clear_rate_blocks();
          go(kMcs8, ms);
        }
      }
    }
  }

  void rate(int64_t ms, const uint64_t *dn, const uint64_t *db, const uint64_t *dt, uint64_t n, uint64_t bad) {
    const int t = _target;
    if (t > top()) return go(top(), ms);
    if (t < lowest()) return go(lowest(), ms);
    if (n && 4 * bad < 3 * n) _fine = ms;
    const int lower = lower_of(t);
    if (!is_wide() && ms - _block_at > 300) {  // silence
      _block_at = _fine = ms;
      if (t > lower) block(t, ms), go(lower, ms);
      return;
    }
    if (!is_wide() && t > kMcs3 && ms - _fine >= 150) return block(t, ms), go(kMcs3, ms);  // nearly all lost: MCS 3 at once
    if (n != dn[t]) {  // another rate is still coming: nothing to judge
      _n = _bad = _turns = 0;
      if (_asks >= 8 && _received >= 0 && _received < t) {
        _refused |= 1u << t;
        block(t, ms), go(_received, ms);
      }
      return;
    }
    _n += dn[t], _bad += db[t], _turns += dt[t];
    // Isolated failures on a wide link (fpvos_rate.h spots detector).
    if (is_wide() && db[t] > 0) {
      _spots = _spots && ms - _spot_at < kWideSpotMs ? _spots + 1u : 1u;
      _spot_at = ms;
      if (_spots >= kWideSpots && t > lower) {
        block(t, ms), go(lower, ms);
        return;
      }
    }
    const bool full = _n >= 64;
    const bool low_latency = _profile == kProfileLowLatency;
    const uint64_t usual = is_wide() ? 2 : 1;
    const uint64_t most_bad = usual + (_profile == kProfileQuality ? 1 : 0) - (low_latency ? 1 : 0);
    if (_n < 24 || (!full && 8 * _bad <= _n && !(low_latency && _bad > most_bad))) return;
    if (8 * _bad > _n || _bad > most_bad) {
      if (t > lower) block(t, ms), go(lower, ms);
      else _n = _bad = _turns = 0;
      return;
    }
    const uint64_t took = _turns, most = kUp[t] * _n;
    const bool good = !_bad && took <= most;
    const bool plenty = !low_latency && (is_wide() ? 4 : 2) * took <= most;
    if (ms - _since >= (is_wide() ? kWideHoldsMs : 2000)) _block_ms[t] = 0;  // it holds
    _n = _bad = _turns = 0;
    const int up = higher_of(t);
    if (!good || up > top() || ms - _since < 300) return;
    // (with half the passes, what went wrong before was a gap in the signal: not waited for unless failed right after climbing)
    int64_t until = _until[up];
    if (plenty && !(_refused >> up & 1u))
      until += (_soon[up] ? int64_t(1000) << (_soon[up] - 1u) : 0) - _block_ms[up];
    if (ms < until) return;
    _soon[t] = 0u;
    go(up, ms), _climbed = true;
  }

  int _most = 5;
  int _want_mhz = 5;
  int _profile = kProfileBalanced;
  int _max_mcs = -1;  // -1: no limit; else index into kStepMcs
  LinkCounts _seen;
  bool _linked = false, _waits = false, _owed = false, _climbed = false;
  uint32_t _soon[kSteps] = {};
  uint32_t _refused = 0, _spots = 0, _dips = 0;
  int64_t _spot_at = 0, _dip_t0 = 0, _dip_last = 0;
  int _target = -1, _received = -1, _asks = 0, _asked_width_count = 0;
  int64_t _ask_at = 0, _since = 0, _block_at = 0, _fine = 0, _wide_at = -10000, _wide40_at = -10000, _wide_fine = 0;
  int64_t _until[kSteps] = {}, _block_ms[kSteps] = {}, _wuntil = 0, _wblock_ms = 0, _wuntil40 = 0, _wblock40_ms = 0;
  int64_t _width_at = 0, _width_from = 0;
  int64_t _up_at = 0, _down_at = 0, _gap = 1000;
  uint64_t _n = 0, _bad = 0, _turns = 0, _up_n = 0, _up_bad = 0, _up_turns = 0;
  uint64_t _down_n = 0, _down_bad = 0, _down_turns = 0, _owed_right = 0;
};

}  // namespace fpvos
