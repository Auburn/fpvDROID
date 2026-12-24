// fpvDROID front end: how strong a weak signal's carrier is over the noise. See carrier_strength.h.
#include "carrier_strength.h"

#include <algorithm>
#include <cmath>

#include "lanes.h"

namespace kp {

namespace {
// The power of a block of n samples as the channel filter left them (y), and of what it took of them (x less y).
struct Power {
  float in = 0, out = 0;
};
template <class N> KP_LANE_FN inline Power power(IqAt<typename N::T> y, IqAt<typename N::T> x, int n) {
  using V = typename N::V;
  constexpr int kN = N::kN, kSide = 4;
  // (four vectors' in N's floats, all of it in 32-bit ones. A stream far over the ADC's full scale is no reason for an
  // infinity)
  const V most = N::all(N::kHalf ? 6e4f : 1e30f);
  v4f in = {}, out = {};
  int i = 0;
  for (; i + kSide * kN <= n; i += kSide * kN) {
    V a[kSide], b[kSide];
    for (int v = 0; v < kSide; v++) {
      const int at = i + kN * v;
      const V r = N::load(y.r + at), q = N::load(y.q + at), dr = N::load(x.r + at) - r, dq = N::load(x.q + at) - q;
      a[v] = r * r + q * q, b[v] = dr * dr + dq * dq;
    }
    N::wide(vmin((a[0] + a[1]) + (a[2] + a[3]), most), [&](int, v4f v) KP_LANE_FN { in += v; });
    N::wide(vmin((b[0] + b[1]) + (b[2] + b[3]), most), [&](int, v4f v) KP_LANE_FN { out += v; });
  }
  Power p = {in[0] + in[1] + in[2] + in[3], out[0] + out[1] + out[2] + out[3]};
  for (; i < n; i++) {
    const float r = N::value(y.r[i]), q = N::value(y.q[i]), dr = N::value(x.r[i]) - r, dq = N::value(x.q[i]) - q;
    p.in += r * r + q * q, p.out += dr * dr + dq * dq;
  }
  return p;
}
}  // namespace

void CarrierStrength::begin() {
  _lately = 0;
  _in = _out = 0;
  std::fill_n(_marks.anew() - kKept, kKept, uint8_t{0});
}

template <class N>
void CarrierStrength::measure(IqAt<typename N::T> y, IqAt<typename N::T> x, int n, const float h[kFirTaps]) {
  Power each[kMost / kBlock];
  N::run([=, to = each]() KP_LANE_FN {
    for (int b = 0; b < n; b += kBlock) to[b / kBlock] = power<N>({y.r + b, y.q + b}, {x.r + b, x.q + b}, std::min(kBlock, n - b));
  });
  constexpr int kTaps = kFirTaps;
  float h0 = 0, h2 = 0;
  for (int i = 0; i < kTaps; i++) h0 += h[i] * h[i], h2 += i >= 2 ? h[i] * h[i - 2] : 0;
  const float taken = 1 - 2 * h[kTaps / 2] + h0;  // (of white noise of power 1 h0 goes through, and so much does not)
  const float least = kNoisy * static_cast<float>(10e6 / _fs);
  float ins[kMost / kBlock], outs[kMost / kBlock];  // each block's, a sample
  int blocks = 0;
  uint8_t *marks = _marks.next(n);
  _marked = marks;
  for (int b = 0; b < n; b += kBlock) {
    const int m = std::min(kBlock, n - b);
    const auto [in, out] = each[b / kBlock];
    const float noise = (out + _out) / taken;  // (of this block and the last one)
    const bool noisy = in + _in - h0 * noise < least * noise;
    _in = in, _out = out;
    if (2 * m >= kBlock || b == 0)
      ins[blocks] = in / static_cast<float>(m), outs[blocks++] = out / static_cast<float>(m);
    // (from the two blocks' middle on, as far as the output has got)
    for (int i = b - _late; i < b + m; i++) marks[i] = noisy;
  }
  // (the chunk's are those of the block in the middle, by size: a burst of interference is not the whole chunk's noise)
  const auto middle = [blocks](float *v) {
    std::nth_element(v, v + blocks / 2, v + blocks);
    return static_cast<double>(v[blocks / 2]);
  };
  const double noise = middle(outs) / taken;
  _carrier = std::max(middle(ins) - noise * h0, 1e-3 * noise);
  _beside = noise * h2;
  const double over = _carrier / std::max(noise * 10e6 / _fs, 1e-20);
  _db = static_cast<float>(10 * std::log10(over));
  _lately += std::min(1., n / (kNoneS * _fs)) * (std::min(over, 1.) - _lately);
  _none = 10 * std::log10(_lately + 1e-9) < kNoneDb;
}

template void CarrierStrength::measure<Lanes32>(IqAt<float>, IqAt<float>, int, const float *);
#if defined(__aarch64__)
template void CarrierStrength::measure<Lanes16>(IqAt<uint16_t>, IqAt<uint16_t>, int, const float *);
#endif

}  // namespace kp
