#include "mute_repair.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>
#include <utility>

namespace kp {
namespace {
constexpr size_t kRinging = 4;  // samples after the zeros that are not the signal yet
constexpr size_t kApart = 6;    // zeros again within so many samples: the same mute
constexpr size_t kTurns = 6;    // sample pairs a frequency is taken from
}  // namespace

size_t MuteRepair::push(const int16_t *iq, size_t n, const int16_t **out) {
  if (_at > kBefore) {
    const size_t old = _at - kBefore;
    _iq.erase(_iq.begin(), _iq.begin() + static_cast<std::ptrdiff_t>(2 * old));
    _at -= old, _looked -= old;
  }
  _iq.insert(_iq.end(), iq, iq + 2 * n);
  const size_t size = _iq.size() / 2;
  while (_looked + kAhead < size) {
    if (!zero(_looked)) {
      _looked++;
      continue;
    }
    const size_t from = _looked, to = end_of(from);
    if (to - from >= kMin && to - from <= kLongest && from >= kBefore) {
      bridge(from, to);
      _looked = to + kRinging;
    } else {
      _looked = to;
    }
  }
  *out = _iq.data() + 2 * _at;
  const size_t done = std::max(_at, _looked - std::min(_looked, kBefore));
  return done - std::exchange(_at, done);
}

// The end of the zeros that begin at `from`, with those that follow them closely.
size_t MuteRepair::end_of(size_t from) const {
  const size_t size = _iq.size() / 2;
  size_t to = from;
  for (;;) {
    while (to < size && zero(to)) to++;
    if (to - from < kMin || to - from > kLongest) return to;
    size_t k = to + 1;
    while (k < to + kApart && k + 1 < size && !(zero(k) && zero(k + 1))) k++;
    if (k >= to + kApart || k + 1 >= size) return to;
    to = k;
  }
}

// The zeros are [from, to).
void MuteRepair::bridge(size_t from, size_t to) {
  const auto x = [&](size_t i) { return std::complex<float>(_iq[2 * i], _iq[2 * i + 1]); };
  size_t a = from - 1;  // the last sample that is the signal: before the one that stands
  while (a > 0 && from - a < 16 && x(a) == x(a - 1)) a--;
  if (a > 0) a--;
  const size_t b = to + kRinging, len = b - a;
  std::complex<float> before = 0, after = 0;
  for (size_t j = 0; j < kTurns; j++) {
    if (a > j) before += x(a - j) * std::conj(x(a - j - 1));
    after += x(b + j + 1) * std::conj(x(b + j));
  }
  if (before == 0.f) before = after;
  const float w0 = std::arg(before), dw = std::arg(after * std::conj(before));
  const float turned = (w0 + dw / 2) * static_cast<float>(len);
  const float miss =
      std::remainder(std::arg(x(b) * std::conj(x(a))) - turned, 2 * std::numbers::pi_v<float>);
  const float p0 = std::arg(x(a)), r0 = std::abs(x(a)), r1 = std::abs(x(b));
  for (size_t k = 1; k < len; k++) {
    const float t = static_cast<float>(k) / static_cast<float>(len);
    const auto v = std::polar(r0 + (r1 - r0) * t, p0 + (w0 + dw * t / 2) * static_cast<float>(k) + miss * t);
    _iq[2 * (a + k)] = static_cast<int16_t>(std::lround(v.real()));
    _iq[2 * (a + k) + 1] = static_cast<int16_t>(std::lround(v.imag()));
  }
  _mutes++;
}

}  // namespace kp
