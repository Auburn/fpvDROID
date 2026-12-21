// fpvDROID decoder: the picture's black and white points. See picture_levels.h.
#include "picture_levels.h"

#include <algorithm>
#include <cmath>

namespace kp {

PictureLevels::PictureLevels(double fs) : _fs(fs), _hist(kBins, 0) {}

void PictureLevels::set_on(bool on) {
  if (on == _on) return;
  _on = on;
  _use = 0;
  restart_count();
}

void PictureLevels::set_std(const VideoStd &s) {
  const double period = _fs / s.fsc;  // samples
  _box = std::max(1, static_cast<int>(period));
  _part = static_cast<float>(period - _box);
  const double a0 = s.window.start_us * 1e-6 * _fs, aw = s.window.width_us * 1e-6 * _fs;
  _from = a0 + aw * kFrom - period / 2;
  _step = aw * (kTo - kFrom) / (kPoints - 1);
  const double lines_s = 1e6 / s.T_us;
  _in = static_cast<float>(1 / (kInS * lines_s));
  restart_count();
}

void PictureLevels::restart_count() {
  std::fill(_hist.begin(), _hist.end(), 0u);
  _count = 0;
  _lines = 0;
  _have_last = false;
}

void PictureLevels::line(const SampleRings &R, double ls, float sign, const LevelPair &lv, bool locked, bool held,
                         float snr) {
  if (!_on) return;
  if (_learned) _use = std::min(1.f, _use + _in);  // (eased in once, as the range is first learned)
  if (held || snr < kLearnSnr) {
    // not clean: what was counted so far is let go (an update, and two in a row, are of a clean signal only)
    if (_count || _have_last) restart_count();
    return;
  }
  if (!locked) return;
  _odd = !_odd;
  if (_odd) return;
  const float depth = lv.blank - lv.tip;
  if (!(depth > 0)) return;
  const int64_t first = static_cast<int64_t>(ls + _from);
  const int64_t last = static_cast<int64_t>(ls + _from + _step * (kPoints - 1)) + _box + 1;
  if (!R.has(first, last)) return;
  // a point's mean to black-to-white units: (sign * sum / period - blank) / (2.5 depth)
  const float per = 1.f / (_box + _part), k = sign * per / (2.5f * depth), off = lv.blank / (2.5f * depth);
  const float bins_per = kBins / (kHi - kLo);
  const float *lr = R.luma.data();
  for (int q = 0; q < kPoints; q++) {
    const int64_t i = static_cast<int64_t>(ls + _from + _step * q);
    float sum = 0;
    for (int j = 0; j < _box; j++) sum += lr[(i + j) & R.mask];
    sum += _part * lr[(i + _box) & R.mask];
    const float y = sum * k - off;
    const int b = static_cast<int>((y - kLo) * bins_per);
    _hist[std::clamp(b, 0, kBins - 1)]++;
  }
  _count += kPoints;
  if (++_lines >= kUpdateLines) update();
}

void PictureLevels::update() {
  // the percentiles, each at the middle of its bin
  const float width = (kHi - kLo) / kBins;
  const auto at = [&](float share) {
    const uint32_t want = static_cast<uint32_t>(share * _count);
    uint32_t seen = 0;
    for (int b = 0; b < kBins; b++) {
      seen += _hist[b];
      if (seen > want) return kLo + (b + 0.5f) * width;
    }
    return kHi;
  };
  const float lo = std::clamp(at(kLow), kBlackLo, kBlackHi), hi = std::clamp(at(kHigh), kWhiteLo, kWhiteHi);
  const bool have_last = _have_last;
  const float last_lo = _last_lo, last_hi = _last_hi;
  std::fill(_hist.begin(), _hist.end(), 0u);
  _count = 0;
  _lines = 0;
  _have_last = true;
  _last_lo = lo;
  _last_hi = hi;
  if (!have_last) return;
  // as far as both updates go
  const float black = std::max(lo, last_lo), white = std::min(hi, last_hi);
  if (!_learned) {
    _black = black;
    _white = std::max(white, black + kMinSpan);
    _learned = true;
    return;
  }
  if (black < _black) _black += kWiden * (black - _black);
  if (white > _white) _white += kWiden * (white - _white);
}

}  // namespace kp
