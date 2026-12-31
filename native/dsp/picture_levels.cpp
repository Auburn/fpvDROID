// fpvDROID decoder: the picture's black and white points. See picture_levels.h.
#include "picture_levels.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace kp {

PictureLevels::PictureLevels(double fs) : _fs(fs), _hist(kBins, 0), _bright(kBins, 0) {}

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
  _line_s = s.T_us * 1e-6;
  _in = static_cast<float>(_line_s / kInS);
  restart_count();
}

void PictureLevels::restart_count() {
  std::fill(_hist.begin(), _hist.end(), 0u);
  std::fill(_bright.begin(), _bright.end(), 0u);
  _lines = _since = 0;
  _last.reset();
}

void PictureLevels::line(const SampleRings &R, double ls, const BrightnessScale &scale, bool locked, bool clean) {
  if (!_on) return;
  if (_learned) _use = std::min(1.f, _use + _in);  // (eased in once, as the range is first learned)
  if (!clean) {
    // what was counted so far is let go (an update, and two in a row, are of a clean signal only)
    if (_lines || _last) restart_count();
    _passing = 0;
    return;
  }
  _since++;
  if (!locked) return;
  _odd = !_odd;
  if (_odd) return;
  if (!(scale.span > 0)) return;
  const int64_t first = static_cast<int64_t>(ls + _from);
  const int64_t last = static_cast<int64_t>(ls + _from + _step * (kPoints - 1)) + _box + 1;
  if (!R.has(first, last)) return;
  // a point's mean to black-to-white units: (sign * sum / period - blank) / span
  const float per = 1.f / (_box + _part), k = scale.sign * per / scale.span, off = scale.blank / scale.span;
  const float bins_per = kBins / (kHistHi - kHistLo);
  const float *lr = R.luma.data();
  int bins[kPoints];
  for (int q = 0; q < kPoints; q++) {
    const int64_t i = static_cast<int64_t>(ls + _from + _step * q);
    float sum = 0;
    for (int j = 0; j < _box; j++) sum += lr[(i + j) & R.mask];
    sum += _part * lr[(i + _box) & R.mask];
    const float y = sum * k - off;
    bins[q] = std::clamp(static_cast<int>((y - kHistLo) * bins_per), 0, kBins - 1);
    _hist[bins[q]]++;
  }
  for (int q = 0; q + kHeld <= kPoints; q++) _bright[*std::min_element(bins + q, bins + q + kHeld)]++;
  if (++_lines >= kUpdateLines) update();
}

// The bin that share of a histogram's points (all of them: total) is reached in, and the level a bin stands for (its
// middle).
int PictureLevels::bin_at(const std::vector<uint32_t> &hist, uint32_t total, float share) {
  const uint32_t want = static_cast<uint32_t>(share * total);
  uint32_t seen = 0;
  for (int b = 0; b < kBins; b++) {
    seen += hist[b];
    if (seen > want) return b;
  }
  return kBins - 1;
}
float PictureLevels::level(int bin) { return kHistLo + (bin + 0.5f) * ((kHistHi - kHistLo) / kBins); }

// What was counted shows. The brightest is the 99th percentile of what holds over kHeld points; a gap is looked for
// from the middle of the picture's brightnesses up to it.
PictureLevels::Seen PictureLevels::seen() const {
  const uint32_t total = kUpdateLines * (kPoints - kHeld + 1);
  const uint32_t few = static_cast<uint32_t>(kGapShare * total);
  const int top = bin_at(_bright, total, kBrightest);
  int end = top;
  for (int b = bin_at(_bright, total, 0.5f) + 1; b < top && b + kGapBins <= kBins && end == top; b++)
    if (std::accumulate(_bright.begin() + b, _bright.begin() + b + kGapBins, 0u) <= few) end = b;
  return {std::clamp(level(bin_at(_hist, kUpdateLines * kPoints, kDarkest)), kBlackLo, kBlackHi),
          std::clamp(level(end), kWhiteLo, kWhiteHi), std::clamp(level(top), kWhiteLo, kWhiteHi)};
}

void PictureLevels::update() {
  const Seen now = seen();
  const std::optional<Seen> last = _last;
  const double took = _since * _line_s;
  restart_count();
  _last = now;
  if (!last) return;
  // as far as both updates go
  const float black = std::max(now.black, last->black), past = std::min(now.past, last->past);
  float white = std::min(now.white, last->white);
  _passing = past > white ? _passing + took : std::max(0., _passing - kPassingFade * took);
  if (_passing > kPassingS) white = past;  // (it has stayed: the camera's)
  if (!_learned) {
    _camera = {black, std::max(white, black + kMinSpan)};
    _white = std::max(_camera.white, past);
    _learned = true;
    return;
  }
  if (black < _camera.black) _camera.black += kWiden * (black - _camera.black);
  if (white > _camera.white) _camera.white += kWiden * (white - _camera.white);
  const float to = std::max(_camera.white, past);
  _white += (to > _white ? kWiden : 1 - static_cast<float>(std::pow(0.1, took / kBackS))) * (to - _white);
}

}  // namespace kp
