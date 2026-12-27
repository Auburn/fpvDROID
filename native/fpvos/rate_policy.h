// When to ask the air unit for a slower, sturdier rate, and when for a faster one again.
//
// The air unit chooses its own rate from what the goggles tell it; this decides what we would tell it. It is the rule
// only: how the request is put into a reply is not known yet (no recording of the goggles asking for a rate), so
// nothing calls this in the app.
//
// What it goes by, per burst: the signal-to-noise ratio the decoder measures (Phy::Burst::snr_db), and whether the code
// could put every codeword right. And the share of the air unit's bursts that came at all: at a weak signal the first
// thing lost is bursts, long before the ones taken read badly.
// MEASURED offline (clean recordings with white noise added, build/re-captures wifi3 and mcs6, the decoder as of
// 2026-12-15), with that ratio on the decoder's own scale (39 dB on the clean recordings):
//   MCS 6: every burst found down to 29 dB, 90% of them at 27, 78% at 24, 23% at 22 (a fifth of blocks not put right).
//   MCS 3: every burst found down to 20 dB, 88% at 17, 80% at 14.5, 72% at 12.
//   MCS 0: NOT MEASURED. Its steps are put 4 dB beneath MCS 3's by guess.
// Down is quick, up is slow and kept to a level well above where the row below fails (Open8030's way, whose times these
// are too: a row that failed is barred for 10 s, doubled each time it fails again within a minute of coming back, to 80 s).
#pragma once
#include <algorithm>
#include <cstdint>

namespace fpvos {

class RatePolicy {
 public:
  struct Row {
    int mcs;
    float down_below;  // leave this row for the one beneath when the ratio is lower (the lowest row: never)
    float up_above;    // go to the one above when it is higher for hold_ms (the highest: never)
  };
  struct Config {
    Row rows[3] = {{0, -1000.0f, 17.0f}, {3, 13.0f, 30.0f}, {6, 27.0f, 1000.0f}};
    uint32_t window_ms = 1000;         // burst hits and misses are counted over this
    float cycle_ms = 5.6f;             // the air unit's cycle: one burst is due each
    float min_hits = 0.85f;            // below this share of due bursts, down
    float max_broken = 0.02f;          // above this share of blocks with a codeword the code could not put right, down
    uint32_t hold_ms = 5000;           // above its level this long before going up
    uint32_t bar_ms = 10000, bar_max_ms = 80000;
    uint32_t forget_ms = 60000;        // a failure within this of coming up doubles the bar
  };

  RatePolicy() : RatePolicy(Config{}) {}
  explicit RatePolicy(const Config &c, int start_mcs = 3) : _c(c) {
    _row = 0;
    for (int i = 0; i < 3; i++)
      if (_c.rows[i].mcs == start_mcs) _row = i;
  }

  // A burst came: its ratio, and whether a block of it had a codeword the code left wrong.
  void burst(uint32_t now_ms, float snr_db, bool broken) {
    roll(now_ms);
    _hits++, _broke += broken;
    _snr = _snr_set ? _snr + 0.1f * (snr_db - _snr) : snr_db;  // (tenth of each burst: over about 50 ms)
    _snr_set = true;
  }

  // Now and then (every 100 ms or so): the rate to ask for, or -1 for no change.
  int tick(uint32_t now_ms) {
    roll(now_ms);
    if (!_window_full) return -1;
    const Row &row = _c.rows[_row];
    const float due = float(_c.window_ms) / _c.cycle_ms;
    const float hits = float(_prev_hits) / due, broke = _prev_hits ? float(_prev_broke) / float(_prev_hits) : 1.0f;
    const bool failing = hits < _c.min_hits || broke > _c.max_broken || (_snr_set && _snr < row.down_below);
    if (failing && _row > 0 && (_prev_hits || hits < _c.min_hits)) {
      // coming down from a row that was only just taken: bar it for longer
      if (_came_up_ms && now_ms - _came_up_ms < _c.forget_ms) _hold[_row] = std::min(_hold[_row] ? _hold[_row] * 2 : _c.bar_ms, _c.bar_max_ms);
      else _hold[_row] = _hold[_row] ? _hold[_row] : _c.bar_ms;
      _barred_until[_row] = now_ms + _hold[_row];
      _row--, _above_since = 0, _came_up_ms = 0, restart(now_ms);
      return _c.rows[_row].mcs;
    }
    if (!failing && _row < 2 && _snr_set && _snr > row.up_above && hits >= 0.98f) {
      if (!_above_since) _above_since = now_ms;
      if (now_ms - _above_since >= _c.hold_ms && int32_t(now_ms - _barred_until[_row + 1]) >= 0) {
        _row++, _above_since = 0, _came_up_ms = now_ms, restart(now_ms);
        return _c.rows[_row].mcs;
      }
    } else {
      _above_since = 0;
    }
    return -1;
  }

  int mcs() const { return _c.rows[_row].mcs; }
  float snr() const { return _snr; }

 private:
  // after a change what was counted belongs to the old rate: a whole window of the new one before judging it
  void restart(uint32_t now_ms) { _hits = _broke = _prev_hits = _prev_broke = 0, _window_full = false, _window_start = now_ms, _snr_set = false; }
  void roll(uint32_t now_ms) {
    if (!_started) _started = true, _window_start = now_ms;
    while (now_ms - _window_start >= _c.window_ms) {
      _prev_hits = _hits, _prev_broke = _broke, _hits = _broke = 0, _window_full = true;
      _window_start += _c.window_ms;
    }
  }
  Config _c;
  int _row = 1;
  bool _started = false, _window_full = false, _snr_set = false;
  uint32_t _window_start = 0, _hits = 0, _broke = 0, _prev_hits = 0, _prev_broke = 0;
  float _snr = 0;
  uint32_t _above_since = 0, _came_up_ms = 0;
  uint32_t _barred_until[3] = {0, 0, 0}, _hold[3] = {0, 0, 0};
};

}  // namespace fpvos
