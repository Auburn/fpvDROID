// fpvDROID decoder: where NTSC's colour subcarrier is. See colour_reference.h.
#include "colour_reference.h"

#include <algorithm>
#include <cmath>

namespace kp {

namespace {
using cf = std::complex<float>;
cf turned(cf z, double by) { return z * std::polar(1.f, static_cast<float>(by)); }
double wrapped(double phase) { return std::remainder(phase, 2 * M_PI); }
}  // namespace

void ColourReference::take(cf burst, float noise, int64_t line, float depth) {
  if (_last < 0) {
    _phase = std::arg(burst);
    _size = std::abs(burst);
    _noise = noise;
    open(kPhaseAtFirst, kDriftAtFirst, 0);
  } else {
    predict(static_cast<double>(std::max<int64_t>(1, line - _last)));
  }
  _last = line;
  _lines = std::min(_lines + 1, kMany);
  _noise += std::max(kLate, 1.f / static_cast<float>(_lines)) * (noise - _noise);
  const float var = kUsualNoise * _noise + kOwnNoise * noise + kLeastNoise;  // the noise in the burst, each way
  const float usual = (kUsualNoise + kOwnNoise) * _noise + kLeastNoise;
  cf at = turned(burst, -_phase);  // the burst against where the subcarrier should be
  if (jumped(at, usual)) {
    const double by = std::arg(_off);
    _phase = wrapped(_phase + by);
    open(0.02, _p[1][1], 0);
    at = turned(at, -by);
    _off = {}, _off_n = 0;
  }
  keep(at, var);
  correct(at, var, usual);
  if (++_in == kBlock) {
    _in = 0;
    if (_head % kSearchEvery == 0) search(depth);
  }
  judge(depth);
}

void ColourReference::moved() {
  if (_last < 0) return;
  open(kPhaseAtFirst, _p[1][1], 0);
  _off = {}, _off_n = 0;
}

// The reference starts over from where it is: this unsure of its phase and its drift, and of the two together, with no
// sway, and with nothing kept for the search.
void ColourReference::open(double phase, double drift, double both) {
  _sway = 0;
  _p[0][0] = phase, _p[1][1] = drift, _p[0][1] = both;
  _p[0][2] = _p[1][2] = 0, _p[2][2] = kSway * kSway;
  _filled = _in = 0;
}

// So many lines on: the phase by its drift, the sway a little less, and both less sure.
void ColourReference::predict(double lines) {
  const double kept = std::exp(-lines / kSwayLines);
  _phase += _drift * lines;
  _sway *= kept;
  auto &p = _p;
  p[0][0] += 2 * lines * p[0][1] + lines * lines * p[1][1] + kPhaseWalk * lines;
  p[0][1] += lines * p[1][1];
  p[0][2] = kept * (p[0][2] + lines * p[1][2]);
  p[1][1] += kDriftWalk * lines;
  p[1][2] *= kept;
  p[2][2] = kept * kept * p[2][2] + kSway * kSway * (1 - kept * kept);
}

// Have a clean signal's bursts lain off the reference, all at one angle to it, for kOffLines lines? (Then _off has it.)
bool ColourReference::jumped(cf at, float usual) {
  const bool clean = _lines > 64 && _size * _size > kOffClean * usual && std::norm(at) > 0.25f * _size * _size;
  if (!clean || std::fabs(std::arg(at)) <= kOffBy || _off_n >= kOffLines) _off = {}, _off_n = 0;
  if (!clean || std::fabs(std::arg(at)) <= kOffBy) return false;
  _off += at / std::abs(at), _off_n++;
  return _off_n >= kOffLines && std::abs(_off) > kOffAlike * static_cast<float>(_off_n);
}

// The burst into the search's blocks.
void ColourReference::keep(cf at, float var) {
  if (_in == 0) {
    _head = (_head + 1) % kBlocks;
    _filled = std::min(_filled + 1, kBlocks);
    _z[_head] = {}, _w[_head] = 0;
  }
  _z[_head] += at / var;
  _w[_head] += 1 / var;
}

// The burst's word on phase, drift and sway, by its worth against how sure each is. (Only what lies across the reference
// says something of the phase: for a burst far off, no more than one a quarter turn off does.)
void ColourReference::correct(cf at, float var, float usual) {
  const cf d = turned(at, -_sway);
  const float share = std::max(kLate * std::min(usual / var, 4.f), 1.f / static_cast<float>(_lines));
  _size += share * (d.real() - _size);
  if (_size > 0) {
    auto &p = _p;
    const double across = std::clamp(d.imag() / _size, -1.f, 1.f), noise = var / (_size * _size);
    const double h[3] = {p[0][0] + p[0][2], p[0][1] + p[1][2], p[0][2] + p[2][2]}, all = h[0] + h[2] + noise;
    const double k[3] = {h[0] / all, h[1] / all, h[2] / all};
    _phase += k[0] * across;
    _drift = std::clamp(_drift + k[1] * across, -kReach, kReach);
    _sway += k[2] * across;
    for (int i = 0; i < 3; i++)
      for (int j = i; j < 3; j++) p[i][j] -= k[i] * h[j];
    // (the blocks are against the reference as it runs now, back to the first of them: they turn with it)
    const cf step = std::polar(1.f, static_cast<float>(k[1] * across * kBlock));
    cf turn = std::polar(1.f, static_cast<float>(-k[0] * across));
    for (int i = 0; i < _filled; i++, turn *= step) _z[(_head - i + kBlocks) % kBlocks] *= turn;
  }
  _phase = wrapped(_phase);
}

// Is the subcarrier somewhere else than the reference has it, and has been for a while? The phase and drift that explain
// the blocks best, against how well the reference explains them.
void ColourReference::search(float depth) {
  const int m = _filled, half = m / 2;
  // Each block counts for no more than the sway leaves of it: some tens of lines of strong bursts that lie to one side are
  // one deviation, not so many witnesses.
  const float cap = _size * _size * static_cast<float>(kSway * kSway * 2 * kSwayLines / kBlock);
  cf z[kBlocks], own[2] = {};
  float worth[2] = {}, most = 0;  // (of either half: the newer blocks, the older ones)
  for (int i = 0; i < m; i++) {
    const int k = (_head - i + kBlocks) % kBlocks;
    const float c = 1 / (1 + _w[k] * cap);
    z[i] = _z[k] * c;
    worth[i >= half] += _w[k] * c;
    own[i >= half] += z[i];
    most += std::norm(z[i]) / (2 * _w[k] * c);
  }
  const float all = worth[0] + worth[1];
  // (how well a phase explains bursts that add up to `along` on it: none, where they lie against it)
  const auto explains = [](float along, float of) { return along > 0 ? along * along / (2 * of) : 0.f; };
  const float mine = explains(own[0].real() + own[1].real(), all);
  if (most - mine < kBetter) return;  // (nothing could do so much better)
  const double step = M_PI / (2.0 * m * kBlock);
  const int from = static_cast<int>((-kReach - _drift) / step), to = static_cast<int>((kReach - _drift) / step);
  float best = 0;
  double drift = 0;
  cf at[2] = {};
  for (int g = from; g <= to; g++) {
    const cf turn = std::polar(1.f, static_cast<float>(g * step * kBlock));
    cf sum[2] = {}, r{1.f, 0.f};
    for (int i = 0; i < m; i++, r *= turn) sum[i >= half] += z[i] * r;
    const float l = std::norm(sum[0] + sum[1]) / (2 * all);
    if (l > best) best = l, drift = g * step, at[0] = sum[0], at[1] = sum[1];
  }
  const cf sum = at[0] + at[1];
  const double lines = m * kBlock;
  if (std::abs(sum) < kLeastBurst * depth * all) return;  // (something always fits noise best, and is of no size)
  if (best - mine < kBetter || (std::fabs(std::arg(sum)) < kOffLeast && std::fabs(drift) * lines < 1.5)) return;
  for (int i = 0; i < 2; i++) {
    const float there = (at[i] * std::conj(sum)).real() / std::abs(sum);
    if (explains(there, worth[i]) - explains(own[i].real(), worth[i]) < kBetter / 4) return;
  }
  // (a straight line fitted through so many lines' phases: this unsure of its end and its slope)
  const double r = 0.02 + 1 / best;
  _phase = wrapped(_phase + std::arg(sum) + drift * (kBlock / 2));
  _drift = std::clamp(_drift + drift, -kReach, kReach);
  _size = std::abs(sum) / all;
  open(4 * r, 12 * r / (lines * lines), 6 * r / lines);
}

// How far the colour is to be believed: whole with a burst to speak of that is well out of the noise and a reference that
// is sure of itself, paler with less, and none without.
void ColourReference::judge(float depth) {
  const float size = std::max(_size, 1e-3f), least = kSmall * depth;
  float sure = std::clamp((size / std::max(least, 1e-6f) - kFaint) / (kPlain - kFaint), 0.f, 1.f);
  // (what noise makes of the size, the mean of so many lines)
  const float by_noise = std::sqrt((kUsualNoise + kOwnNoise) * _noise * kLate / 2 + 1e-12f);
  if (_size > kStandsOut * by_noise && _size > kFaint * least) {
    if (++_seen >= kCameraLines) {
      _whole += (_camera ? 1.f / 256 : 1.f) * (_size - _whole);
      _camera = true;
      _seen = kCameraLines;
    }
    _missing = 0;
  } else {
    _seen = 0;
    _missing = _size + 2 * by_noise < 0.25f * _whole ? _missing + 1 : std::max(0, _missing - 1);
    if (_missing >= kMissingLines) _camera = false, _whole = 0;
  }
  if (!_camera) sure *= std::clamp(size / (kMaybeNoise * by_noise) - 1, 0.f, 1.f);
  const float power = size * size;
  sure *= power / (power + kPaler * _noise + 1e-12f) * std::exp(-0.5f * static_cast<float>(std::min(_p[0][0], 20.)));
  _drawn = std::max(size, least) / std::max(sure, kLeastSure);
  _on = _lines > kFirst && sure > kLeastSure && _size > 0;
}

}  // namespace kp
