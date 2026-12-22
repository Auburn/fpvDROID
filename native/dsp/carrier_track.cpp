// fpvDROID front end: a weak signal's carrier followed ahead of the discriminator. See carrier_track.h.
#include "carrier_track.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "atan.h"
#include "vec.h"

namespace kp {

namespace {
// The products are of samples two apart, so half of an angle is the turn a sample, in turns
constexpr float kTurns = 0.5f / 6.28318531f;
float ramp(float x, float a, float b) { return std::clamp((x - a) / (b - a), 0.f, 1.f); }
int64_t floor_div(int64_t a, int64_t b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

// Adds `by` times a low-pass cut at mhz to the taps h.
void add_lowpass(std::vector<float> &h, double mhz, double by, double fs) {
  const int n = static_cast<int>(h.size());
  std::vector<double> v(h.size());
  double sum = 0;
  const double fc = mhz * 1e6 / fs;
  for (int i = 0; i < n; i++) {
    const double k = i - n / 2, a = 2 * M_PI * (i + 1) / (n + 1);
    v[i] = (k == 0 ? 2 * fc : std::sin(2 * M_PI * fc * k) / (M_PI * k)) * (0.5 - 0.5 * std::cos(a));
    sum += v[i];
  }
  for (int i = 0; i < n; i++) h[i] += static_cast<float>(by * v[i] / sum);
}
}  // namespace

CarrierTrack::CarrierTrack(double fs, bool half) : _fs(fs), _narrow(half) {
  for (auto *v : {&_yr, &_yq, &_zr, &_zq, &_freq}) v->assign(kKept + kMost, 0.f);
  for (auto *v : {&_fr, &_fq}) v->assign(1 + kMost + EvenFir::kOver, 0.f);
  for (auto *v : {&_sr, &_sq}) v->assign(2 * kRing, 0.f);
  _f.assign(kRing, 0.f);
  _add.assign(kMost, 0.f);
  _late.assign(kKept + kMost, 0);
  _noisy.assign(kMost, 0);
  for (int k = 0; k < kFilters; k++) {
    const float db = static_cast<float>(kFromDb + k) + 0.5f, open = ramp(db, kOpenDb, kOpenAllDb);
    const float colour = std::max(kLeastColour + (1 - kLeastColour) * ramp(db, kColourDb[0], kColourDb[1]), open);
    std::vector<float> h(kTaps, 0.f);
    add_lowpass(h, 0.7 + 0.5 * ramp(db, 0, 6), 1 - open, fs);
    add_lowpass(h, 2.8, open - colour, fs);
    add_lowpass(h, 4.5 + 2.5 * ramp(db, 8, 12), colour, fs);
    _bank.push_back(std::move(h));
  }
}

// How far the carrier is over the noise, off what the channel filter took (white noise: as much of it a MHz inside the
// filter as outside): for the chunk, and for every block of it.
void CarrierTrack::measure(const float *yr, const float *yq, const float *xr, const float *xq, int n, const float *h,
                           int ntaps) {
  float h0 = 0, h2 = 0;
  for (int i = 0; i < ntaps; i++) h0 += h[i] * h[i], h2 += i >= 2 ? h[i] * h[i - 2] : 0;
  const float taken = 1 - 2 * h[ntaps / 2] + h0;  // (of white noise of power 1 h0 goes through, and so much does not)
  const float least = kNoisy * static_cast<float>(10e6 / _fs);
  float ins[kMost / kBlock], outs[kMost / kBlock];  // each block's, a sample
  int blocks = 0;
  uint8_t *late = _late.data() + kKept;
  for (int b = 0; b < n; b += kBlock) {
    const int m = std::min(kBlock, n - b);
    float in = 0, out = 0;
    for (int i = b; i < b + m; i++) {
      const float dr = xr[i] - yr[i], dq = xq[i] - yq[i];
      in += yr[i] * yr[i] + yq[i] * yq[i];
      out += dr * dr + dq * dq;
    }
    const float noise = (out + _blk_out) / taken;  // (of this block and the last one)
    const bool noisy = in + _blk_in - h0 * noise < least * noise;
    _blk_in = in, _blk_out = out;
    if (2 * m >= kBlock || b == 0)
      ins[blocks] = in / static_cast<float>(m), outs[blocks++] = out / static_cast<float>(m);
    // (from the two blocks' middle on, as far as the output has got)
    for (int i = b - kDelay; i < b + m; i++) late[i] = noisy;
  }
  // (the chunk's are those of the block in the middle, by size: a burst of interference is not the whole chunk's noise)
  const auto middle = [blocks](float *v) {
    std::nth_element(v, v + blocks / 2, v + blocks);
    return static_cast<double>(v[blocks / 2]);
  };
  const double noise = middle(outs) / taken, carrier = std::max(middle(ins) - noise * h0, 1e-3 * noise);
  const double over = carrier / std::max(noise * 10e6 / _fs, 1e-20);
  _db = static_cast<float>(10 * std::log10(over));
  _carrier += std::min(1., n / (kNoneS * _fs)) * (std::min(over, 1.) - _carrier);
  _none = 10 * std::log10(_carrier + 1e-9) < kNoneDb;
  _own = static_cast<float>(carrier * (2 * kSpan + 1));
  _of_noise = static_cast<float>(noise * h2 * (2 * kSpan + 1));
}

// The carrier's frequency at every point of the grid the samples in hand reach.
void CarrierTrack::points(int n, double period) {
  const int64_t last = floor_div(_at + n - 1 - 2 * kSpan, kGrid), k_at = floor_div(_at, kGrid);
  const float *yr = _yr.data() + kKept - (_at - k_at * kGrid), *yq = _yq.data() + kKept - (_at - k_at * kGrid);
  while (_next <= last) {
    const int cnt = static_cast<int>(std::min<int64_t>(last - _next + 1, kPiece));
    // every second sample times the conjugate of the one two before it (0.1 us), and those added up about each point
    const float *a = yr + kGrid * (_next - k_at) - 2 * kSpan, *b = yq + kGrid * (_next - k_at) - 2 * kSpan;
    float pr[2 * (kPiece + kSpan)], pq[2 * (kPiece + kSpan)];
    for (int j = 0; j < 2 * (cnt + kSpan) - 1; j++) {  // (the last is 2 kSpan on from the last point's first)
      const float r = a[2 * j], q = b[2 * j], r0 = a[2 * j - 2], q0 = b[2 * j - 2];
      pr[j] = r * r0 + q * q0;
      pq[j] = q * r0 - r * q0;
    }
    float ar[kPiece + kSpan], aq[kPiece + kSpan];  // (by twos first: the points are two products apart)
    for (int j = 0; j < cnt + kSpan - 1; j++) ar[j] = pr[2 * j] + pr[2 * j + 1], aq[j] = pq[2 * j] + pq[2 * j + 1];
    float sr[kPiece], sq[kPiece];
    for (int i = 0; i < cnt; i++) {
      float x = pr[2 * (i + kSpan)] - _of_noise, y = pq[2 * (i + kSpan)];
      for (int t = 0; t < kSpan; t++) x += ar[i + t], y += aq[i + t];
      sr[i] = x, sq[i] = y;
    }
    lines_before(cnt, period, sr, sq);
    put(cnt, sr, sq);
  }
}

// The next cnt points, by their sums.
void CarrierTrack::put(int cnt, const float *sr, const float *sq) {
  const Atan at = atan_constants();
  float f[kPiece];
  for (int i = 0; i < cnt; i++) f[i] = atan2_bf(sq[i], sr[i], kTurns, at);
  for (int i = 0; i < cnt; i++) {
    const int64_t k = (_next + i) & (kRing - 1);
    _sr[k] = _sr[k + kRing] = sr[i], _sq[k] = _sq[k + kRing] = sq[i], _f[k] = f[i];
  }
  _next += cnt, _points += cnt;
}

// The points the hole has, and those that have samples of either side of it in their sums, are as the line before had
// them; and what that had counts for less by every whole line that is lost.
void CarrierTrack::lost(uint64_t n, double period) {
  if (!_following || n == 0 || period <= 0) return;
  const double lines = std::floor(static_cast<double>(n) / period);
  _at += std::llround(static_cast<double>(n) - lines * period);
  if (const float left = std::pow(kLines, static_cast<float>(lines)); lines > 0)
    for (auto *v : {&_sr, &_sq})
      for (float &x : *v) x *= left;
  const int64_t whole = floor_div(_at + 2 * kSpan + 2 + kGrid - 1, kGrid);  // the first point of samples after it alone
  while (_next < whole) {
    const int cnt = static_cast<int>(std::min<int64_t>(whole - _next, kPiece));
    float sr[kPiece] = {}, sq[kPiece] = {};
    lines_before(cnt, period, sr, sq);
    put(cnt, sr, sq);
  }
}

// What the lines before had at the cnt points from _next on, onto their sums.
void CarrierTrack::lines_before(int cnt, double period, float *sr, float *sq) {
  // (a line back lies between two points of the grid: the one `whole` back and the one before that)
  const double back = period / kGrid;
  const int whole = static_cast<int>(back);
  if (whole + 1 + kPiece > kRing || _points <= whole + 2) return;
  const float part = static_cast<float>(back - whole), k0 = kLines * (1 - part), k1 = kLines * part;
  const float *r = _sr.data() + ((_next - whole - 1) & (kRing - 1)),
              *q = _sq.data() + ((_next - whole - 1) & (kRing - 1));
  float hr[kPiece], hq[kPiece];
  for (int i = 0; i < cnt; i++) hr[i] = k0 * r[i + 1] + k1 * r[i], hq[i] = k0 * q[i + 1] + k1 * q[i];
  if (const float sure = ramp(_db, kSureDb[0], kSureDb[1]);
      sure > 0 && _own > 0) {  // (another frequency than theirs: kAnew)
    float along[kPiece];
    for (int i = 0; i < cnt; i++)
      along[i] = (sr[i] * hr[i] + sq[i] * hq[i]) / std::sqrt(hr[i] * hr[i] + hq[i] * hq[i] + 1e-20f);
    constexpr float kKeep = 1 - 4.f / kAnewPoints;
    const float full = 1 / (_own * kAnewPoints * (kAnew[1] - kAnew[0]));
    for (int i = 0; i < cnt;) {  // (four points at a time)
      const int first = static_cast<int>((_next + i) & 3), e = std::min(cnt, i + 4 - first);
      if (first == 0) _along *= kKeep, _by_itself[0] *= kKeep, _by_itself[1] *= kKeep;
      for (int t = i; t < e; t++) _along += along[t], _by_itself[0] += sr[t], _by_itself[1] += sq[t];
      const float all = std::sqrt(_by_itself[0] * _by_itself[0] + _by_itself[1] * _by_itself[1]),
                  short_by = all - _along;
      const float g = 1 - sure * std::clamp(short_by * full - kAnew[0] / (kAnew[1] - kAnew[0]), 0.f, 1.f);
      for (; i < e; i++) hr[i] *= g, hq[i] *= g;
    }
  }
  for (int i = 0; i < cnt; i++) sr[i] += hr[i], sq[i] += hq[i];
}

// The samples kAhead back, turned back by the frequency (a straight line from point to point), into _z; and that
// frequency at each into _freq.
void CarrierTrack::turn_back(int n) {
  const int64_t t0 = _at - kAhead, k0 = floor_div(t0, kGrid);
  const int skip = static_cast<int>(t0 - k0 * kGrid), spans = (skip + n + kGrid - 1) / kGrid;
  float g[kMost / kGrid + 4], each[kMost + 2 * kGrid];
  for (int i = 0; i <= spans; i++) g[i] = _f[(k0 + i) & (kRing - 1)];
  static_assert(kMost / kGrid + 2 <= kRing && kGrid == 4);  // (so many points a chunk reaches, all in the ring at once)
  for (int i = 0; i < spans; i++) {
    const float a = g[i], d = g[i + 1] - a;
    each[4 * i] = a + 0.125f * d, each[4 * i + 1] = a + 0.375f * d;
    each[4 * i + 2] = a + 0.625f * d, each[4 * i + 3] = a + 0.875f * d;
  }
  float *freq = _freq.data() + kKept;
  std::memcpy(freq, each + skip, static_cast<size_t>(n) * sizeof(float));
  // The phase, 2^32 a turn, so that it wraps by itself: the frequencies added up, four samples at a time.
  typedef int32_t v4s __attribute__((vector_size(16)));
  typedef uint32_t v4w __attribute__((vector_size(16)));
  constexpr float kTurn = 4294967296.f;
  int32_t phase[kMost];
  uint32_t p = _phase;
  int i = 0;
  for (v4w at = {p, p, p, p}; i + 4 <= n; i += 4) {
    const v4w none = {}, a = reinterpret_cast<v4w>(__builtin_convertvector(load4(freq + i) * kTurn, v4s));
    const v4w b = a + __builtin_shufflevector(none, a, 0, 4, 5, 6),
              d = b + __builtin_shufflevector(none, b, 0, 1, 4, 5) + at;
    std::memcpy(phase + i, &d, sizeof d);
    at = __builtin_shufflevector(d, d, 3, 3, 3, 3);
  }
  if (i > 0) p = static_cast<uint32_t>(phase[i - 1]);
  for (; i < n; i++) {
    p += static_cast<uint32_t>(static_cast<int32_t>(freq[i] * kTurn));
    phase[i] = static_cast<int32_t>(p);
  }
  _phase = p;
  const float *yr = _yr.data() + kKept - kAhead, *yq = _yq.data() + kKept - kAhead;
  float *__restrict zr = _zr.data() + kKept, *__restrict zq = _zq.data() + kKept;
  for (int k = 0; k < n; k++) {
    // sine and cosine: folded to a quarter turn either side, two short polynomials (to 1e-3)
    const float x = static_cast<float>(phase[k]) * (6.28318531f / kTurn), ax = std::fabs(x);
    const bool far = ax > 1.57079637f;
    const float y = far ? 3.14159274f - ax : ax, y2 = y * y;
    const float s0 = y * (1.f + y2 * (-0.16605f + y2 * 0.00761f)), c0 = 1.f + y2 * (-0.4967f + y2 * 0.03705f);
    const float s = x < 0 ? -s0 : s0, c = far ? -c0 : c0;
    zr[k] = yr[k] * c + yq[k] * s;
    zq[k] = yq[k] * c - yr[k] * s;
  }
}

// A chunk comes in: the end of the last one goes in front of it.
void CarrierTrack::take(const float *yr, const float *yq, int n) {
  for (auto [to, from] : {std::pair(&_yr, yr), std::pair(&_yq, yq)}) {
    std::memmove(to->data(), to->data() + _in, kKept * sizeof(float));
    std::memcpy(to->data() + kKept, from, static_cast<size_t>(n) * sizeof(float));
  }
  _in = n;
}

// From here on it is followed: until now the stream was as it came, turned back by nothing.
void CarrierTrack::begin() {
  _following = true;
  _phase = 0;
  _carrier = 0;
  for (int i = kKept - kTaps; i < kKept; i++) _zr[i] = _yr[i - kAhead], _zq[i] = _yq[i - kAhead], _freq[i] = 0;
  _next = floor_div(_at - kAhead, kGrid);
  _points = 0;
  _blk_in = _blk_out = 0;
  std::fill_n(_late.begin(), kKept, uint8_t{0});
}

CarrierTrack::Stream CarrierTrack::follow(const float *yr, const float *yq, const float *xr, const float *xq, int n,
                                          double period, const float *taps, int ntaps) {
  take(yr, yq, n);
  if (!_following) begin();
  measure(yr, yq, xr, xq, n, taps, ntaps);
  points(n, period);
  turn_back(n);
  // (n samples and the one before them, all as they are given out now: that is what the discriminator wants in front)
  if (_none) {
    const size_t bytes = static_cast<size_t>(n + 1) * sizeof(float);
    std::memcpy(_fr.data(), _yr.data() + kKept - kDelay - 1, bytes);
    std::memcpy(_fq.data(), _yq.data() + kKept - kDelay - 1, bytes);
    std::fill_n(_add.begin(), n, 0.f);
  } else {
    _narrow.set(_bank[static_cast<size_t>(std::clamp(_db - kFromDb, 0.f, kFilters - 1.f))].data());
    _narrow.run(_zr.data() + kKept - kTaps, n + 1, _fr.data());
    _narrow.run(_zq.data() + kKept - kTaps, n + 1, _fq.data());
    const float mhz = static_cast<float>(_fs / 1e6), *freq = _freq.data() + kKept - kTaps / 2;
    for (int i = 0; i < n; i++) _add[i] = freq[i] * mhz;
  }
  std::memcpy(_noisy.data(), _late.data() + kKept - kDelay, static_cast<size_t>(n));
  std::memmove(_late.data(), _late.data() + n, kKept);
  for (auto *v : {&_zr, &_zq, &_freq}) std::memmove(v->data(), v->data() + n, kKept * sizeof(float));
  _at += n;
  return {_fr.data() + 1, _fq.data() + 1, _add.data()};
}

CarrierTrack::Stream CarrierTrack::pass(const float *yr, const float *yq, int n) {
  take(yr, yq, n);
  _following = false;
  _at += n;
  return {_yr.data() + kKept - kDelay, _yq.data() + kKept - kDelay, nullptr};
}

void CarrierTrack::passed(const float *yr, const float *yq, int m, int n) {
  take(yr, yq, m);
  _following = false;
  _at += n;
}

}  // namespace kp
