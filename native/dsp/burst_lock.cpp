// fpvDROID decoder: what the bursts say of a line's colour. See burst_lock.h.
#include "burst_lock.h"

#include <algorithm>
#include <cmath>

namespace kp {

using cf = std::complex<float>;

bool BurstLock::line(const Burst &b, int64_t li, float depth, bool &pal_v) {
  _bursts.add(b.mean, b.noise);
  if (_pal) return follow_pal(b, li, depth, pal_v);
  pal_v = false;
  _ref.take(b.mean, b.noise, li, depth);
  _phase = _ref.phase();
  const cf d = b.mean * std::polar(1.f, static_cast<float>(-_phase));
  note(li, d, std::abs(d), std::fabs(std::arg(d)));
  _size = _ref.size();
  return _on = _ref.on();
}

bool BurstLock::follow_pal(const Burst &burst, int64_t li, float depth, bool &pal_v) {
  const cf b = burst.mean;
  const double pred = _last_line < 0 ? std::arg(b) : _phase + _dphi * (li - _last_line);
  const cf d = b * std::polar(1.f, static_cast<float>(-pred));  // the burst against the reference
  double e = std::arg(d);
  // The burst sits 45 degrees either side of the reference: at baseband a normal line's burst (135 deg in U/V) lands at
  // -45, a V-switched line's (225 deg) at +45.
  pal_v = e > 0;
  e += pal_v ? -M_PI / 4 : M_PI / 4;
  if (_last_line < 0) {
    _phase = pred + e;
  } else if (li - _last_line == 1) {
    // this line's burst and the last line's together: their sum is on the subcarrier (see the header)
    const double pair = std::arg(d + _last_d);
    _phase = pred + kPairStep * pair;
    drift(kPairDrift * pair, li);
  } else {
    _phase = pred + kEachStep * e;
    drift(kEachDrift * e, li);
  }
  _phase = std::remainder(_phase, 2 * M_PI);
  note(li, d, std::abs(b), static_cast<float>(std::fabs(e)));
  _size = _mag;
  // a burst near the expected size (~1/4 of the sync depth) and steady, in a signal whose sync is not too noisy
  return killer(!_noise.noisy && _mag > 0.08f * depth && _err < 0.5f);
}

// How calm the colour is drawn (NTSC). A noisy signal's, by its sync or by its bursts: kNoisyCalm. Else, with the sync's
// snr known and under kEachHi: t of the way from sharp to kEachCalm, which it is at kEachLo and under.
Calm BurstLock::calm() const {
  if (_pal) return {};
  if (_noise.noisy || !_bursts.clean) return kNoisyCalm;
  if (_snr <= 0 || _snr >= kEachHi) return {};
  const float t = std::min(1.f, (kEachHi - _snr) / (kEachHi - kEachLo));
  return {1.f - t * (1.f - kEachCalm.share), static_cast<int>(std::lround(t * kEachCalm.cells))};
}

// How noisy the colour is, and how far the noise filter goes: by the colour path's noise over the bursts, from not at
// all (at kNoiseLo of the bursts' size and under, and until enough of them are in) to whole (kNoiseHi and over).
LineNoise BurstLock::noise() const {
  if (_bursts.lines < kMin || _bursts.power <= 0) return {};
  const float over = std::sqrt(_bursts.noise / _bursts.power);
  return {std::clamp((over - kNoiseLo) / (kNoiseHi - kNoiseLo), 0.f, 1.f), _bursts.noise};
}

// A burst has been followed: d, the burst against the reference as it was predicted, and e, its |phase error|.
void BurstLock::note(int64_t li, cf d, float mag, float e) {
  _last_line = li;
  _last_d = d;
  _mag += 0.05f * (mag - _mag);
  _err += 0.05f * (e - _err);
}

// The colour killer, with hysteresis: a count that a good burst raises by one (to 60 at most) and a bad one lowers
// by two. Colour comes on at 40 and goes off at 0.
bool BurstLock::killer(bool ok) {
  _good = ok ? std::min(_good + 1, 60) : std::max(_good - 2, 0);
  if (!_on && _good >= 40) _on = true;
  if (_on && _good == 0) _on = false;
  return _on;
}

}  // namespace kp
