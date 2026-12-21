// fpvDROID decoder: the levels a noisy signal's lines are drawn against. See drawn_levels.h.
#include "drawn_levels.h"

#include <algorithm>
#include <cmath>

namespace kp {

void DrawnLevels::set_std(const VideoStd &s) {
  _half = static_cast<int>(std::lround(_fs / (2 * s.fsc)));
  _blank = _depth = Followed{};
  _in_use = _sure = false;
}

void DrawnLevels::restart() {
  _blank.p = kUnknown;
  _in_use = false;
}

void DrawnLevels::begin_field() { _blank.p += kFieldStep; }

bool DrawnLevels::read(const SyncSamples &s, double ls, const double (&us)[2], int gap, float sign, Reading &r) const {
  const int64_t i0 = std::llround(ls + us[0] * 1e-6 * _fs), i1 = std::llround(ls + us[1] * 1e-6 * _fs) - gap;
  if (i1 <= i0 || !s.has(i0, i1 + gap)) return false;
  float sum = 0, sq = 0;
  for (int64_t i = i0; i < i1; i++) {
    const float x = 0.5f * (s[i] + s[i + gap]);
    sum += x;
    sq += x * x;
  }
  const float n = static_cast<float>(i1 - i0), mean = sum / n;
  r = {sign * mean, std::max(0.f, sq / n - mean * mean) / kWorth + kFloor};
  return true;
}

void DrawnLevels::line(const SyncSamples &s, double ls, float sign, LevelPair kept, bool noisy) {
  Reading tip, porch;
  if (!read(s, ls, kTipUs, 0, sign, tip) || !read(s, ls, kPorchUs, _half, sign, porch)) return;
  const Reading depth{porch.mean - tip.mean, porch.var + tip.var};
  if (!noisy) _sure = true;
  const bool deep = std::fabs(depth.mean - _depth.x) < kSameDepth * _depth.x;
  const bool gated = noisy && _sure;
  if (!gated || deep || std::fabs(porch.mean - _blank.x) < kNearBlank * _depth.x) _blank.take(porch, kBlankStep);
  else _blank.p += kBlankStep;
  if (!gated || deep) _depth.take(depth, kDepthStep);
  if (!(_depth.x > 0.05f)) {  // (no signal's: noise from the start)
    _in_use = false;
    return;
  }
  const float near = kAgree * _depth.x;
  const bool agree = std::fabs(kept.blank - _blank.x) < near && std::fabs(kept.blank - kept.tip - _depth.x) < near;
  _in_use = noisy || (_in_use && !agree);
}

}  // namespace kp
