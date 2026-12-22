// fpvDROID decoder: the colour reference. See burst_lock.h.
#include "burst_lock.h"

#include <algorithm>
#include <cmath>

namespace kp {

using cf = std::complex<float>;

bool BurstLock::line(const Burst &burst, int64_t li, float depth, bool &pal_v) {
  const cf b = burst.mean;
  const float mag = std::abs(b);
  const double pred = _last_line < 0 ? std::arg(b) : _phase + _dphi * (li - _last_line);
  _bursts.add(b, burst.noise);
  const Way now = way();
  const bool mean = now == Way::mean;
  if (mean != _mean) {
    _mean = mean;
    _avg = {};
  }
  pal_v = false;
  if (mean) return follow_mean(b, mag, burst.noise, pred, li);
  const cf d = b * std::polar(1.f, static_cast<float>(-pred));  // the burst against the reference
  double e = std::arg(d);
  if (_pal) {
    // The burst sits 45 degrees either side of the reference: at baseband a normal line's burst (135 deg
    // in U/V) lands at -45, a V-switched line's (225 deg) at +45.
    pal_v = e > 0;
    e += pal_v ? -M_PI / 4 : M_PI / 4;
  }
  if (_last_line < 0) {
    _phase = pred + e;
  } else if (_pal && li - _last_line == 1) {
    // this line's burst and the last line's together: their sum is on the subcarrier (see the header)
    const double pair = std::arg(d + _last_d);
    _phase = pred + kPairStep * pair;
    drift(kPairDrift * pair, li);
  } else {
    _phase = pred + kEachStep * e;
    drift(kEachDrift * e, li);
  }
  _phase = std::remainder(_phase, 2 * M_PI);
  note(li, d, mag, static_cast<float>(std::fabs(e)));
  _size = _mag;
  // a burst near the expected size (~1/4 of the sync depth) and steady, in a signal whose sync is not too noisy
  return killer(now == Way::each && _mag > 0.08f * depth && _err < 0.5f);
}

bool BurstLock::follow_mean(cf b, float mag, float nv, double pred, int64_t li) {
  const cf d = b * std::polar(1.f, static_cast<float>(-pred));
  _avg.add(d, mag, nv);
  const float coh = _avg.coherence();
  const double ez = std::arg(_avg.z), step = kStep * ez;
  if (_avg.leads()) drift(kDrift * ez, li);  // (not through a fade: see the header)
  _phase = std::remainder(pred + step, 2 * M_PI);
  _avg.z *= std::polar(1.f, static_cast<float>(-step));  // (the mean is against the reference, and turns with it)
  note(li, d, mag, std::fabs(std::arg(d)));
  if (!_avg.known()) return _on;  // (as it was, until there is a mean to go by)
  const bool on = killer(coh > (_on ? kOff : kOn));
  // the burst's size as the mean has it, and the saturation down by the signal's share (LineColour::size divides)
  const float s = std::norm(_avg.z), share = s / std::max(s + kNoise * _avg.noise, 1e-12f);
  _size = std::abs(_avg.z) / std::max(share, 0.02f);
  return on;
}

// How calm the colour is drawn. Averaged (Way::mean): kMeanCalm. Line by line, NTSC, with the sync's snr known and
// under kEachHi: t of the way from sharp to kEachCalm, which it is at kEachLo and under.
Calm BurstLock::calm() const {
  if (_mean) return kMeanCalm;
  if (_pal || _snr <= 0 || _snr >= kEachHi) return {};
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
