// fpvDROID decoder: a colour separator that works on whole lines. See line_separator.h.
//
// The passes over a line are written out four samples at a time (v4f: NEON on a phone, SSE on a PC): every one of
// them is a plain sum of products with nothing carried from one sample to the next, which is what the per-sample
// chains of picture_filters.cpp cannot be.
#include "line_separator.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstring>

#include "half.h"
#include "pixels.h"
#include "vec.h"

namespace kp {

namespace {

// Two doubles at a time, and two 64-bit integers (onto_grid).
typedef double v2d __attribute__((vector_size(16)));
typedef int64_t v2l __attribute__((vector_size(16)));

inline v4f vmin(v4f a, v4f b) { return a < b ? a : b; }
inline v4f vmax(v4f a, v4f b) { return a > b ? a : b; }
inline v4f vabs(v4f a) { return vmax(a, -a); }

double bessel_i0(double x) {
  double s = 1, t = 1;
  for (int k = 1; k < 60; k++) {
    t *= (x / (2 * k)) * (x / (2 * k));
    s += t;
    if (t < 1e-14 * s) break;
  }
  return s;
}

double sinc(double x) { return x == 0 ? 1.0 : std::sin(M_PI * x) / (M_PI * x); }

// A tap of a Kaiser-windowed sinc low-pass, -6 dB at fc cycles a sample: the one tau samples from the middle of a
// kernel that reaches `half` samples either side.
double tap(double tau, double half, double fc, double beta) {
  const double r = tau / half;
  return 2 * fc * sinc(2 * fc * tau) * bessel_i0(beta * std::sqrt(std::max(0.0, 1 - r * r))) / bessel_i0(beta);
}

// n taps as floats, scaled to add up to 1 (a gain of 1 at 0).
void normalised(const double *v, float *h, int n) {
  double sum = 0;
  for (int i = 0; i < n; i++) sum += v[i];
  for (int i = 0; i < n; i++) h[i] = static_cast<float>(v[i] / sum);
}

// The gain of n taps at w rad a sample.
double gain_at(const float *h, int n, double w) {
  std::complex<double> g{};
  for (int t = 0; t < n; t++) g += static_cast<double>(h[t]) * std::polar(1.0, -w * t);
  return std::abs(g);
}

// An odd-length low-pass of such taps.
void lowpass(float *h, int taps, double fc, double beta = 5.0) {
  double v[64];
  for (int i = 0; i < taps; i++) v[i] = tap(i - taps / 2, taps / 2, fc, beta);
  normalised(v, h, taps);
}

// p[0 .. n) with its ends held for k entries either side: p has that much room before and after it
template <typename T> inline void hold_ends(T *p, int n, int k) {
  const T first = p[0], last = p[n - 1];
  for (int i = 0; i < k; i++) p[-1 - i] = first, p[n + i] = last;
}

// ... a copy of in[0 .. n) with them, into pad (n + 2 k): pad + k is in[0]
inline void held(const float *in, float *pad, int n, int k) {
  std::memcpy(pad + k, in, static_cast<size_t>(n) * sizeof(float));
  hold_ends(pad + k, n, k);
}

// out[x] = sum of h[t] in[x + t - TAPS / 2], x in [0, n), n a multiple of 4: in has TAPS / 2 entries before in[0]
// and after in[n - 1]. h is the same from either end, so each pair of taps is one product.
template <int TAPS> inline void fir(const float *in, float *out, const float *h, int n) {
  constexpr int k = TAPS / 2;
  v4f hv[k + 1];
  for (int t = 0; t <= k; t++) hv[t] = all4(h[t]);
  // Eight outputs a pass: the second four's entries are the first four's, four further on, so all but four of
  // them are read once for both.
  int x = 0;
  for (; x + 8 <= n; x += 8) {
    v4f a = hv[k] * load4(in + x), b = hv[k] * load4(in + x + 4);
    for (int t = 0; t < k; t++) {
      a += hv[t] * (load4(in + x - k + t) + load4(in + x + k - t));
      b += hv[t] * (load4(in + x + 4 - k + t) + load4(in + x + 4 + k - t));
    }
    store4(out + x, a);
    store4(out + x + 4, b);
  }
  for (; x < n; x += 4) {
    v4f acc = hv[k] * load4(in + x);
    for (int t = 0; t < k; t++) acc += hv[t] * (load4(in + x - k + t) + load4(in + x + k - t));
    store4(out + x, acc);
  }
}

// A pass over n entries of some rows (n a multiple of 4), four at a time: get(x) works out what belongs at x ..
// x + 3 and put(x, .) stores it. Two fours a pass, both worked out before either is stored, so that the compiler
// takes them side by side (each step for the one and then for the other, their loads and stores in pairs). A
// four's steps hang on one another from its loads to its stores, and a phone's core gets through two such chains
// side by side sooner than through one and then the other: the comb's pass is 173 instructions for 8 pixels on
// arm64 so, where one four a pass is 80, and with the other passes written so the decoder takes 2 % less time on
// an LG G7.
template <typename G, typename P> inline void by_fours(int n, G get, P put) {
  int x = 0;
  for (; x + 8 <= n; x += 8) {
    const auto a = get(x), b = get(x + 4);
    put(x, a);
    put(x + 4, b);
  }
  for (; x < n; x += 4) put(x, get(x));
}

// A row of w pixels: px(x) gives pixels x .. x + 3 (for the last ones it may read up to three past the row's end,
// which are not stored).
template <typename F> inline void fill_row(uint32_t *row, int w, F px) {
  by_fours(w & ~3, px, [&](int x, v4u p) { store_lanes(row + x, p, 4); });
  if (w & 3) store_lanes(row + (w & ~3), px(w & ~3), w & 3);
}

}  // namespace

LineSeparator::LineSeparator(double fs, int width, const FilterColour &filter, bool half)
    : _fs(fs), _w(width), _n((kPre + width + kPost + 7) & ~7), _filter(filter) {
#if defined(__aarch64__)
  _half = half;
#else
  (void)half;
#endif
}

void LineSeparator::set_std(const VideoStd &s) {
  const double us = _fs * 1e-6;
  _pal = &s == &kPal;
  _lag = _pal ? 2 : 1;
  _a0 = (s.window.start_us - kLateUs) * us;
  _step = s.window.width_us * us / _w;
  _wsc = 2 * M_PI * s.fsc / _fs;
  const double fg = _fs / _step;  // the grid's rate
  // the burst (5.3 to 7.8 us after the sync's edge), less what the colour low-pass takes to settle at its ends
  _b0 = kPre + static_cast<int>(std::lround((5.8 + kLateUs - s.window.start_us) / s.window.width_us * _w));
  _b1 = kPre + static_cast<int>(std::lround((7.4 + kLateUs - s.window.start_us) / s.window.width_us * _w));
  // The resampler: a low-pass with its edge at kEdgeMhz (the grid's Nyquist is 6.8: what lies above would fold back
  // into the picture, and an FM signal's noise is strongest there), for each of kPhases + 1 points between two
  // samples. And how much of the subcarrier it keeps, the mean over those points (flat across them): 0.92 of PAL's,
  // its edge not far above; 0.997 of NTSC's.
  const double fc = kEdgeMhz * 1e6 / _fs, half = kTaps / 2;
  _h.resize(kPhases + 1);
  double kept = 0;
  for (int ph = 0; ph <= kPhases; ph++) {
    double v[kTaps];
    for (int t = 0; t < kTaps; t++) v[t] = tap(t - (half - 1) - static_cast<double>(ph) / kPhases, half, fc, 6.0);
    float *h = _h[ph].data();
    normalised(v, h, kTaps);
    kept += gain_at(h, kTaps, _wsc);
  }
  _kept = static_cast<float>(kept / (kPhases + 1));
#if defined(__aarch64__)
  if (_half) {
    _h16.resize(kPhases + 1);
    for (int ph = 0; ph <= kPhases; ph++)
      for (int t = 0; t < kTaps; t++) _h16[ph][t] = half::to16(_h[ph][t]);
  }
#endif
  _ec.resize(_n);
  _es.resize(_n);
  for (int x = 0; x < _n; x++) {
    const double a = _wsc * _step * x;
    _ec[x] = static_cast<float>(std::cos(a));
    _es[x] = static_cast<float>(std::sin(a));
  }
  lowpass(_hc, kCT, 1.3e6 / fg);  // colour: the U / V bandwidth
  lowpass(_hy, kYT, 1.0e6 / fg);  // brightness below the colour band, line against line
  lowpass(_h3, kLT, 3.0e6 / fg);  // a line without colour: the notch chain's 3 MHz
#if defined(__aarch64__)
  if (_half) {
    _ec16.resize(_n);
    _es16.resize(_n);
    for (int x = 0; x < _n; x++) {
      const double a = _wsc * _step * x;
      _ec16[x] = half::to16(std::cos(a));
      _es16[x] = half::to16(std::sin(a));
    }
    for (int t = 0; t <= kCT / 2; t++) _hc16[t] = half::to16(_hc[t]);
    for (int t = 0; t <= kYT / 2; t++) _hy16[t] = half::to16(_hy[t]);
    for (int t = 0; t <= kLT / 2; t++) _h316[t] = half::to16(_h3[t]);
    for (auto *a : {&_mr16, &_mi16, &_y16, &_yr16}) a->assign(static_cast<size_t>(_n + 2 * kPad), 0);
    for (auto *a : {&_u16, &_v16, &_pu16, &_pv16}) a->assign(_n, 0);
    for (Line &l : _line) {
      l.s16.assign(static_cast<size_t>(_n + 2 * kPad), 0);
      for (auto *a : {&l.qr16, &l.qi16, &l.yl16}) a->assign(_n, 0);
    }
  }
#endif
  const size_t padded = static_cast<size_t>(_n + 2 * kPad), calm_room = 4;  // (calm_colour reads a little past)
  for (auto *a : {&_yr, &_mr, &_mi, &_y}) a->assign(padded, 0.f);
  for (auto *a : {&_su, &_sv}) a->assign(padded + calm_room, 0.f);
  for (auto *a : {&_u, &_v, &_cu, &_cv, &_pu, &_pv}) a->assign(_n, 0.f);
  _in.assign(static_cast<size_t>(_n * _step) + 4 * kTaps, 0.f);
  for (Line &l : _line) {
    l.s.assign(padded, 0.f);
    for (auto *a : {&l.qr, &l.qi, &l.yl}) a->assign(_n, 0.f);
  }
  forget();
  // (the roll-off's kernel is in pixels of this grid)
  _roll = false;
  set_luma_mhz(_roll_mhz);
}

void LineSeparator::set_luma_mhz(float mhz) {
  // (a new kernel only once it has moved a tenth of a MHz: the noise reading wanders a little all the time)
  if (mhz > 0 && _roll && std::fabs(mhz - _roll_mhz) < 0.1f) return;
  _roll = mhz > 0;
  _roll_mhz = mhz;
  if (_roll) lowpass(_hl, kLT, mhz * 1e6 / (_fs / _step));
#if defined(__aarch64__)
  for (int t = 0; t <= kLT / 2; t++) _hl16[t] = half::to16(_hl[t]);
#endif
}

void LineSeparator::forget() {
  for (Line &l : _line) {
    l.at = Place{};
    l.have = l.col = false;
  }
  _drawn = {};
}

// The oldest of the lines kept makes room for the one that has ended, at `at`: nothing of it yet.
LineSeparator::Line &LineSeparator::next(Place at) {
  _last = (_last + 1) % kKept;
  Line &l = _line[_last];
  l.at = at;
  l.have = l.col = false;
  return l;
}

void LineSeparator::pass(Place at) { next(at); }

std::optional<Burst> LineSeparator::take(const SampleRings &R, double ls, Place at, float sign, LevelPair lv) {
  Line &l = next(at);
  // (The levels are the signal's the right way up, sync_levels.h. In the stream an upside-down signal's blanking,
  // its sync at the high-frequency end, is at minus the level: taken against the level itself its picture came out
  // darker by twice that, most of it black.)
  l.depth = lv.blank - lv.tip;
  l.sign = sign;
  l.blank = sign * lv.blank;
  const int n = _n;
  const double base = ls + _a0 - kPre * _step;  // the line's first sample
  const int64_t first = static_cast<int64_t>(std::floor(base)) - (kTaps / 2 - 1);
  const int64_t last = static_cast<int64_t>(std::floor(base + (n - 1) * _step)) + kTaps / 2 + 1;
  if (first < 0 || !R.has(first, last) || l.depth <= 0) return std::nullopt;
  // the ring's stretch in one piece: as it lies in the ring, or a copy of it where it runs over the ring's end
  const size_t span = static_cast<size_t>(last - first + 1), from = static_cast<size_t>(first) & SampleRings::mask;
  const float *in = R.luma.data() + from;
  if (from + span > SampleRings::kSize) {
    if (_in.size() < span) _in.resize(span);
    R.read(first, _in.data(), span);
    in = _in.data();
  }
#if defined(__aarch64__)
  if (_half) onto_grid16(l, in, span, base, first);
  else
#endif
    onto_grid(l, in, base, first);
  // Whole, the colour band and the brightness below it are for the comb, which a line that is drawn grey never
  // comes to: of such a line only the burst is read. Whether a line is in colour the burst lock says once it has
  // that burst (refer). So a line after one in colour gets them whole here, and a line after one that was not gets
  // its colour band over the burst and no more (and of the mix what the low-pass reaches from there): refer()
  // makes the rest for the few of those that are in colour after all. (A grey picture then takes a fifth less of
  // the decoder's time, measured on an LG G7.)
#if defined(__aarch64__)
  if (_half) {
    if (_was_col) colour16(l, 0, n);
    else colour16(l, std::max(_b0, 0) & ~7, std::min((_b1 + 7) & ~7, n));
  } else
#endif
  if (_was_col) {
    bands(l);
  } else {
    const int x0 = std::max(_b0, 0) & ~3, x1 = std::min((_b1 + 3) & ~3, n), reach = (kCT / 2 + 3) & ~3;
    mix(l, std::max(x0 - reach, 0), std::min(x1 + reach, n));
    fir<kCT>(_mr.data() + kPad + x0, l.qr.data() + x0, _hc, x1 - x0);
    fir<kCT>(_mi.data() + kPad + x0, l.qi.data() + x0, _hc, x1 - x0);
  }
  l.ph0 = std::remainder(_wsc * base, 2 * M_PI);
  l.have = true;
  return burst_of(l);
}

// The line against the subcarrier, pixels [x0, x1) of it (multiples of 4), into _mr and _mi: low-passed, that is
// the colour band at baseband. The rows' ends are held for the low-pass (an end the stretch does not reach holds
// what it had, which a low-pass kept to the stretch does not come to).
void LineSeparator::mix(const Line &l, int x0, int x1) {
  const float *s = l.s.data() + kPad + x0, *ec = _ec.data() + x0, *es = _es.data() + x0;
  float *mr = _mr.data() + kPad, *mi = _mi.data() + kPad;
  by_fours(
      x1 - x0,
      [&](int x) {
        const v4f sv = load4(s + x);
        return std::array<v4f, 2>{sv * load4(ec + x), -sv * load4(es + x)};
      },
      [&](int x, const std::array<v4f, 2> &m) {
        store4(mr + x0 + x, m[0]);
        store4(mi + x0 + x, m[1]);
      });
  hold_ends(mr, _n, kPad);
  hold_ends(mi, _n, kPad);
}

// The line's colour band at baseband, whole, and its brightness below the colour band.
void LineSeparator::bands(Line &l) {
  const int n = _n;
  mix(l, 0, n);
  fir<kCT>(_mr.data() + kPad, l.qr.data(), _hc, n);
  fir<kCT>(_mi.data() + kPad, l.qi.data(), _hc, n);
  fir<kYT>(l.s.data() + kPad, l.yl.data(), _hy, n);
}

// The stream's samples at `in` (from its sample `first` on) onto the pixel grid, 0 at blanking and 1 at white: each
// pixel kTaps of the stream's samples round it, by the weights for where between two samples it falls. The row's
// ends are held, for the filters that read it in place (bands, grey).
void LineSeparator::onto_grid(Line &l, const float *in0, double base, int64_t first) {
  const float kn = l.sign / (2.5f * l.depth), off = l.blank;
  float *s = l.s.data() + kPad;
  const std::array<float, kTaps> *tab = _h.data();
  const int n = _n;
  // Where two pixels (x: their numbers) are in the stream: the entry of `in` each one's taps begin at, and which
  // of the kPhases + 1 sets of taps is for where between two samples it falls. (off0: the stream sample that is
  // in[0], and the taps before a point.)
  const v2d basev = {base, base}, stepv = {_step, _step};
  const v2l off0 = {first + (kTaps / 2 - 1), first + (kTaps / 2 - 1)};
  struct Places {
    v2l i, ph;
  };
  const auto places = [&](v2d x) __attribute__((always_inline)) {
    const v2d p = basev + x * stepv;
    const v2l i0 = __builtin_convertvector(p, v2l);
    const v2d between = p - __builtin_convertvector(i0, v2d);
    return Places{i0 - off0, __builtin_convertvector(between * static_cast<double>(kPhases) + 0.5, v2l)};
  };
  // a pixel's kTaps products, added up to four
  const auto point = [&](int64_t i, int64_t ph) __attribute__((always_inline)) {
    const float *h = tab[ph].data(), *in = in0 + i;
    return load4(h) * load4(in) + load4(h + 4) * load4(in + 4) + load4(h + 8) * load4(in + 8) + load4(h + 12) * load4(in + 12);
  };
  // A pixel is its four sums added up as (a[0] + a[1]) + (a[2] + a[3]): of two pixels at once that is their
  // neighbouring lanes added, and of the two results theirs again.
  const auto pairs = [](v4f a, v4f b) __attribute__((always_inline)) {
    return __builtin_shufflevector(a, b, 0, 2, 4, 6) + __builtin_shufflevector(a, b, 1, 3, 5, 7);
  };
  const v4f offv = all4(off), knv = all4(kn);
  // Eight pixels a pass where the line has them, x .. x + 7 as four pairs (xa .. xd), and four a pass for what is
  // left (n is a multiple of 4). (One pixel a pass, its place worked out by itself and its sums added one after the
  // other, was 33 instructions a pixel on arm64 where four a pass are 21, and an eighth of the decoder's time on an
  // LG G7. Eight a pass are 22 a pixel and take 2 % less of the decoder's time than four there: a pixel's steps
  // hang on one another from its place to its sum, and the phone's core gets through eight such chains side by
  // side sooner than through four and then four.)
  v2d xa = {0, 1}, xb = {2, 3}, xc = {4, 5}, xd = {6, 7};
  int x = 0;
  for (; x + 8 <= n; x += 8, xa += 8.0, xb += 8.0, xc += 8.0, xd += 8.0) {
    const Places a = places(xa), b = places(xb), c = places(xc), d = places(xd);
    const v4f a0 = point(a.i[0], a.ph[0]), a1 = point(a.i[1], a.ph[1]);
    const v4f a2 = point(b.i[0], b.ph[0]), a3 = point(b.i[1], b.ph[1]);
    const v4f a4 = point(c.i[0], c.ph[0]), a5 = point(c.i[1], c.ph[1]);
    const v4f a6 = point(d.i[0], d.ph[0]), a7 = point(d.i[1], d.ph[1]);
    store4(s + x, (pairs(pairs(a0, a1), pairs(a2, a3)) - offv) * knv);
    store4(s + x + 4, (pairs(pairs(a4, a5), pairs(a6, a7)) - offv) * knv);
  }
  for (; x < n; x += 4, xa += 4.0, xb += 4.0) {
    const Places a = places(xa), b = places(xb);
    const v4f a0 = point(a.i[0], a.ph[0]), a1 = point(a.i[1], a.ph[1]);
    const v4f a2 = point(b.i[0], b.ph[0]), a3 = point(b.i[1], b.ph[1]);
    store4(s + x, (pairs(pairs(a0, a1), pairs(a2, a3)) - offv) * knv);
  }
  hold_ends(s, n, kPad);
}

#if defined(__aarch64__)
namespace {
// (onto_grid16's steps as functions of their own: a lambda is not compiled for the FP16 instructions)
// a pixel's 16 products of taps h and samples x, as eight sums of two
KP_HALF_INLINE float16x8_t point16(const uint16_t *h, const uint16_t *x) {
  using namespace half;
  return vfmaq_f16(vmulq_f16(load8h(h), load8h(x)), load8h(h + 8), load8h(x + 8));
}
// eight pixels' eight sums each to one sum each, in a pixel's place
KP_HALF_INLINE float16x8_t eight16(float16x8_t p0, float16x8_t p1, float16x8_t p2, float16x8_t p3, float16x8_t p4,
                                   float16x8_t p5, float16x8_t p6, float16x8_t p7) {
  const float16x8_t r0 = vpaddq_f16(vpaddq_f16(p0, p1), vpaddq_f16(p2, p3));
  const float16x8_t r1 = vpaddq_f16(vpaddq_f16(p4, p5), vpaddq_f16(p6, p7));
  return vpaddq_f16(r0, r1);
}
}  // namespace

// onto_grid() in 16-bit floats (half.h): the line's stretch of the ring made 16-bit already against the levels
// ((in - blank) x kn: 0 at blanking, 1 at white, where a 16-bit float keeps 1 part in 2048 of each, a quarter of an
// 8-bit level at white), then each pixel's 16 products as two vectors of eight, and eight pixels' sums added up
// side by side (three pairwise adds for eight pixels). The places and the taps' phases as onto_grid's, to the bit.
KP_HALF_CODE void LineSeparator::onto_grid16(Line &l, const float *in0, size_t span, double base, int64_t first) {
  using namespace half;
  const float kn = l.sign / (2.5f * l.depth), off = l.blank;
  if (_in16.size() < span + 8) _in16.resize(span + 8);
  uint16_t *in = _in16.data();
  {
    const float32x4_t vo = vdupq_n_f32(off), vk = vdupq_n_f32(kn);
    size_t i = 0;
    for (; i + 8 <= span; i += 8) {
      const float32x4_t a = vmulq_f32(vsubq_f32(vld1q_f32(in0 + i), vo), vk);
      const float32x4_t b = vmulq_f32(vsubq_f32(vld1q_f32(in0 + i + 4), vo), vk);
      store8h(in + i, vcvt_high_f16_f32(vcvt_f16_f32(a), b));
    }
    for (; i < span; i++) in[i] = to16((in0[i] - off) * kn);
  }
  uint16_t *s = l.s16.data() + kPad;
  const std::array<uint16_t, kTaps> *tab = _h16.data();
  const int n = _n;
  const v2d basev = {base, base}, stepv = {_step, _step};
  const v2l off0 = {first + (kTaps / 2 - 1), first + (kTaps / 2 - 1)};
  struct Places {
    v2l i, ph;
  };
  const auto places = [&](v2d x) __attribute__((always_inline)) {
    const v2d p = basev + x * stepv;
    const v2l i0 = __builtin_convertvector(p, v2l);
    const v2d between = p - __builtin_convertvector(i0, v2d);
    return Places{i0 - off0, __builtin_convertvector(between * static_cast<double>(kPhases) + 0.5, v2l)};
  };
  v2d xa = {0, 1}, xb = {2, 3}, xc = {4, 5}, xd = {6, 7};
  int x = 0;
  for (; x + 8 <= n; x += 8, xa += 8.0, xb += 8.0, xc += 8.0, xd += 8.0) {
    const Places a = places(xa), b = places(xb), c = places(xc), d = places(xd);
    const auto pt = [&](const v2l &i, const v2l &ph, int k) { return std::pair(tab[ph[k]].data(), in + i[k]); };
    const auto [h0, x0] = pt(a.i, a.ph, 0);
    const auto [h1, x1] = pt(a.i, a.ph, 1);
    const auto [h2, x2] = pt(b.i, b.ph, 0);
    const auto [h3, x3] = pt(b.i, b.ph, 1);
    const auto [h4, x4] = pt(c.i, c.ph, 0);
    const auto [h5, x5] = pt(c.i, c.ph, 1);
    const auto [h6, x6] = pt(d.i, d.ph, 0);
    const auto [h7, x7] = pt(d.i, d.ph, 1);
    store8h(s + x, eight16(point16(h0, x0), point16(h1, x1), point16(h2, x2), point16(h3, x3), point16(h4, x4),
                           point16(h5, x5), point16(h6, x6), point16(h7, x7)));
  }
  hold_ends(s, n, kPad);
}
#endif

// The line's burst as the burst lock takes it: against an oscillator whose phase is 0 at sample 0 of the stream
// (the line's own starts at ph0), in MHz, at its size in the signal (Burst): the resampler kept _kept of it.
Burst LineSeparator::burst_of(const Line &l) const {
  float br = 0, bi = 0;
  const float *qr = l.qr.data(), *qi = l.qi.data();
#if defined(__aarch64__)
  float fr[kBurstMost], fi[kBurstMost];
  if (_half) {  // (the sums in 32-bit)
    for (int x = _b0; x < _b1; x++) fr[x - _b0] = half::to32(l.qr16[x]), fi[x - _b0] = half::to32(l.qi16[x]);
    qr = fr - _b0, qi = fi - _b0;
  }
#endif
  for (int x = _b0; x < _b1; x++) br += qr[x], bi += qi[x];
  const float cnt = static_cast<float>(_b1 - _b0);
  br /= cnt, bi /= cnt;
  float var = 0;
  for (int x = _b0; x < _b1; x++) var += (qr[x] - br) * (qr[x] - br) + (qi[x] - bi) * (qi[x] - bi);
  const float c = static_cast<float>(std::cos(l.ph0)), sn = static_cast<float>(std::sin(l.ph0));
  const float mhz = 2.5f * l.depth / _kept;
  return Burst{std::complex<float>(br * c + bi * sn, bi * c - br * sn) * mhz, var / cnt * mhz * mhz};
}

void LineSeparator::refer(const LineColour &c) {
  Line &l = _line[_last];
  l.col = c.on && l.have;
  l.calm = c.calm;
  const double a = -(l.ph0 + c.phase);
  l.rr = static_cast<float>(std::cos(a));
  l.ri = static_cast<float>(std::sin(a));
  l.vr = c.v_switched ? -l.ri : l.ri;  // (a line whose V is switched is mirrored back with the turn: Line)
  l.vi = c.v_switched ? -l.rr : l.rr;
  // (the burst's size is the signal's, in MHz; the line is in black to white, and its colour, as the burst was, is
  // what the resampler kept)
  l.k_uv = 0.215f * 2.5f * l.depth / std::max(_kept * c.size, 1e-6f);
  const bool whole = _was_col;  // (as take() found it for this line)
  _was_col = l.col;
  if (!l.col) return;
#if defined(__aarch64__)
  if (_half) {
    if (!whole) colour16(l, 0, _n);
    turn16(l);
    return;
  }
#endif
  if (!whole) bands(l);  // (take() made the burst alone)
  const v4f rr = all4(l.rr), ri = all4(l.ri), vr = all4(l.vr), vi = all4(l.vi);
  float *qr = l.qr.data(), *qi = l.qi.data();
  const int n = _n;
  by_fours(
      n,
      [&](int x) {
        const v4f r = load4(qr + x), i = load4(qi + x);
        return std::array<v4f, 2>{r * rr - i * ri, r * vr + i * vi};
      },
      [&](int x, const std::array<v4f, 2> &q) {
        store4(qr + x, q[0]);
        store4(qi + x, q[1]);
      });
}

bool LineSeparator::draw(uint32_t *row, BlackWhite bw) {
  const Line &cur = back(0), &mid = back(_lag), &up = back(2 * _lag);
  if (mid.at.field != cur.at.field || mid.at.k != cur.at.k - _lag) return false;
  // (what runs on from the row above, if that is the row drawn last: PAL's mean if it was in colour too, calm
  // colour if its colour was calm too)
  const bool calm = mid.col && mid.calm.share > 0;
  const bool below = mid.at.field == _drawn.field && mid.at.k == _drawn.k + 1;
  const bool above_col = below && mid.col && _drawn.col, runs_on = below && calm && _drawn.calm;
  _drawn = {mid.at.field, mid.at.k, mid.col, calm};
  if (!mid.have) {
    std::fill(row, row + _w, 0xff000000u);
#if defined(__aarch64__)
  } else if (_half && !mid.col) {
    draw16(row, nullptr, mid, nullptr, false, false, bw);
#endif
  } else if (!mid.col) {
    grey(row, mid, bw);
  } else {
    // A line to comb with: in colour as this one is, in row k of its field, on the same side of any jump in the
    // stream. (One whose own burst was off still counts: the reference is the lock's, smoothed over lines.)
    const auto beside = [&](const Line &x, int64_t k) {
      return x.col && x.at.field == mid.at.field && x.at.k == k && x.at.epoch == mid.at.epoch ? &x : nullptr;
    };
    const Line *a = beside(up, mid.at.k - _lag), *b = beside(cur, mid.at.k + _lag);
#if defined(__aarch64__)
    if (_half) {
      draw16(row, a, mid, b, above_col, runs_on, bw);
      return true;
    }
#endif
    separate(a, mid, b);
    if (_pal) mean_with_above(above_col);
    if (calm) calm_colour(mid, runs_on);
    if (_filter.on()) size_by_brightness(mid);
    paint(row, rolled_off(), mid.k_uv, bw);
  }
  return true;
}

// A line without colour: through 3 MHz, grey.
void LineSeparator::grey(uint32_t *row, const Line &l, BlackWhite bw) {
  float *y = _y.data() + kPad;
  fir<kLT>(l.s.data() + kPad, y, _h3, _n);
  const v4f b = all4(bw.black), g = all4(bw.gain());
  fill_row(row, _w, [&](int x) { return grey_px((load4(y + kPre + x) - b) * g); });
}

// The 3-line comb: mid with up and dn where they are given (the lines lag() rows above and below it). Its brightness
// into _y, and its colour, on the reference, into _u and _v.
void LineSeparator::separate(const Line *up, const Line &mid, const Line *dn) {
  const float *s = mid.s.data() + kPad, *qr = mid.qr.data(), *qi = mid.qi.data(), *yl = mid.yl.data();
  // (a neighbour that is not there: the line itself, at no weight)
  const float *uyl = up ? up->yl.data() : yl, *uqr = up ? up->qr.data() : qr, *uqi = up ? up->qi.data() : qi;
  const float *dyl = dn ? dn->yl.data() : yl, *dqr = dn ? dn->qr.data() : qr, *dqi = dn ? dn->qi.data() : qi;
  const v4f gu = all4(up ? 1.f : 0.f), gd = all4(dn ? 1.f : 0.f), none = all4(kNone), inv = all4(1.f / (kNone - kFull));
  const v4f zero = all4(0.f), one = all4(1.f), half = all4(0.5f), two = all4(2.f), tiny = all4(1e-12f);
  const v4f near2 = all4(kNear * kNear);
  const v4f rr = all4(mid.rr), ri = all4(mid.ri), vr = all4(mid.vr), vi = all4(mid.vi);
  const float *ec = _ec.data(), *es = _es.data();
  float *y = _y.data() + kPad, *u = _u.data(), *v = _v.data();
  const bool calm = mid.calm.share > 0;
  const int n = _n;
  // four pixels from x on: their brightness, and their colour on the reference
  const auto four = [&](int x) {
    const v4f l = load4(yl + x), cr = load4(qr + x), ci = load4(qi + x);
    // each neighbour as far as its brightness below the colour band matches the line's
    const v4f wu = gu * vmin(vmax((none - vabs(l - load4(uyl + x))) * inv, zero), one);
    const v4f wd = gd * vmin(vmax((none - vabs(l - load4(dyl + x))) * inv, zero), one);
    const v4f m = vmax(wu, wd);
    // ... and of the two, more of the one whose colour band is nearer to this line's the same way round (the same
    // colour) or the other way round (the same brightness detail). Where the colour changes from one line to the
    // next and the brightness does not, that is the neighbour on this line's side of the change: the other one's
    // colour would leave a row of dots in the brightness. (kNear: within that of each other they count alike.)
    const v4f ur = load4(uqr + x), ui = load4(uqi + x), dr = load4(dqr + x), di = load4(dqi + x);
    const v4f eu = vmin((cr - ur) * (cr - ur) + (ci - ui) * (ci - ui), (cr + ur) * (cr + ur) + (ci + ui) * (ci + ui));
    const v4f ed = vmin((cr - dr) * (cr - dr) + (ci - di) * (ci - di), (cr + dr) * (cr + dr) + (ci + di) * (ci + di));
    const v4f pu = wu * (ed + near2), pd = wd * (eu + near2), ws = one / vmax(pu + pd, tiny);
    const v4f nr = (pu * ur + pd * dr) * ws, ni = (pu * ui + pd * di) * ws;
    const v4f hr = cr - half * m * (cr - nr), hi = ci - half * m * (ci - ni);
    // brightness: the line less that colour put back on the subcarrier (turned off the reference again first)
    const v4f ar = hi * vr + hr * rr, ai = hi * vi - hr * ri;
    const v4f yv = load4(s + x) - two * (ar * load4(ec + x) - ai * load4(es + x));
    // colour, faded where neither neighbour matches (a calm line's is not: it is smoothed, calm_colour)
    const v4f g = calm ? one : m;
    return std::array<v4f, 3>{yv, hr * g, hi * g};
  };
  by_fours(n, four, [&](int x, const std::array<v4f, 3> &p) {
    store4(y + x, p[0]);
    store4(u + x, p[1]);
    store4(v + x, p[2]);
  });
}

// PAL: the colour drawn (_u, _v) is the mean of this line's and the line above's. V is switched on one of the two,
// so an error of hue turns their colours opposite ways and falls out of the mean (a little saturation with it).
// there: the line above is at hand (the row drawn last, in colour); else this line's colour is drawn as it is.
void LineSeparator::mean_with_above(bool there) {
  float *u = _u.data(), *v = _v.data(), *pu = _pu.data(), *pv = _pv.data();
  const v4f share = all4(there ? 0.5f : 0.f);
  const int n = _n;
  by_fours(
      n,
      [&](int x) {
        const v4f nu = load4(u + x), nv = load4(v + x);
        return std::array<v4f, 4>{nu + share * (load4(pu + x) - nu), nv + share * (load4(pv + x) - nv), nu, nv};
      },
      [&](int x, const std::array<v4f, 4> &c) {
        store4(u + x, c[0]);
        store4(v + x, c[1]);
        store4(pu + x, c[2]);
        store4(pv + x, c[3]);
      });
}

// A noisy signal's colour: _u and _v become the mean over some pixels either side, and of that only the line's share
// (Calm) is this line's, the rest what the rows above had. runs_on: there are such rows (else this row starts over).
void LineSeparator::calm_colour(const Line &l, bool runs_on) {
  const int n = _n, hw = std::min(l.calm.cells * kCalmCell + kCalmCell / 2, kPad);  // (cells, in pixels)
  float *u = _u.data(), *v = _v.data(), *pu = _su.data(), *pv = _sv.data();
  held(u, pu, n, kPad);
  held(v, pv, n, kPad);
  const float k = 1.f / (2 * hw + 1), share = runs_on ? l.calm.share : 1.f;
  float au = 0, av = 0;
  for (int i = kPad - hw; i <= kPad + hw; i++) au += pu[i], av += pv[i];  // pixels -hw .. hw of x = 0
  float *cu = _cu.data(), *cv = _cv.data();
  // The sums run on along the row: a pixel's is the one before's and the difference of the entry that comes in at
  // the far end and the one that goes out at the near end. Only that is carried from pixel to pixel, so four pixels
  // a pass: the four differences at once, the four sums by them one after the other, and the rest at once again.
  // (The last pixel's difference reads one entry past the padded row. The row has it, calm_room, and it goes
  // nowhere.)
  const float *in_u = pu + kPad + hw + 1, *out_u = pu + kPad - hw, *in_v = pv + kPad + hw + 1, *out_v = pv + kPad - hw;
  const v4f kv = all4(k), sh = all4(share);
  for (int x = 0; x < n; x += 4) {
    const v4f du = load4(in_u + x) - load4(out_u + x), dv = load4(in_v + x) - load4(out_v + x);
    const float u1 = au + du[0], u2 = u1 + du[1], u3 = u2 + du[2];
    const float v1 = av + dv[0], v2 = v1 + dv[1], v3 = v2 + dv[2];
    const v4f su = {au, u1, u2, u3}, sv = {av, v1, v2, v3};
    au = u3 + du[3], av = v3 + dv[3];
    const v4f ou = load4(cu + x), ov = load4(cv + x);
    const v4f nu = ou + sh * (su * kv - ou), nv = ov + sh * (sv * kv - ov);
    store4(cu + x, nu);
    store4(cv + x, nv);
    store4(u + x, nu);
    store4(v + x, nv);
  }
}

// Behind the channel filter: the picture's colour in _u and _v sized for the brightness it lies on, a stretch at a
// time, as filter_colour.h has it. Of the burst, which k_uv goes by, the filter let through what it lets through of
// a colour at blanking; of a stretch's colour, what it lets through at the stretch's brightness: the line's below
// the colour band, its mean over the stretch, in MHz the way the stream had it (the line is 0 at blanking and 1
// at white, the right way up). What calm_colour keeps for the rows below is the colour as the filter left it.
void LineSeparator::size_by_brightness(const Line &l) {
  constexpr int kStretch = FilterColour::kStretch;
  const float white = 2.5f * l.depth * l.sign, blank = l.blank;
  const float k = 1 / _filter.gain(blank);
  const float *yl = l.yl.data() + kPre;
  float *u = _u.data() + kPre, *v = _v.data() + kPre;
  for (int x = 0; x < _w; x += kStretch) {
    v4f sum = load4(yl + x);
    for (int i = 4; i < kStretch; i += 4) sum += load4(yl + x + i);
    const float y = ((sum[0] + sum[1]) + (sum[2] + sum[3])) * (1.f / kStretch);
    const v4f size = all4(k * _filter.gain(blank + y * white));
    for (int i = 0; i < kStretch; i += 4) {
      store4(u + x + i, load4(u + x + i) * size);
      store4(v + x + i, load4(v + x + i) * size);
    }
  }
}

// The brightness separate() left, rolled off by how clean the sync reads (sync_snr): where it then is.
const float *LineSeparator::rolled_off() {
  float *y = _y.data() + kPad;
  if (!_roll) return y;
  hold_ends(y, _n, kPad);
  fir<kLT>(y, _yr.data(), _hl, _n);
  return _yr.data();
}

// The picture's pixels: brightness y by the picture's black and white points, and the colour in _u and _v by k_uv.
void LineSeparator::paint(uint32_t *row, const float *y, float k_uv, BlackWhite bw) {
  const v4f k = all4(-k_uv), b = all4(bw.black), g = all4(bw.gain());
  const float *yp = y + kPre, *up = _u.data() + kPre, *vp = _v.data() + kPre;
  fill_row(row, _w, [&](int x) { return yuv_px((load4(yp + x) - b) * g, load4(up + x) * k, load4(vp + x) * k); });
}

#if defined(__aarch64__)
// ---- the passes over a line in 16-bit floats (half.h) ------------------------------------------------------------
// The same steps as those in 32-bit, eight pixels at a time. A line is 0 at blanking and 1 at white and ends as 8-bit
// pixels: a 16-bit float keeps an eighth of an 8-bit level at white, and finer the darker.
namespace {
using namespace half;

// G eights of outputs of fir16
template <int TAPS, int G>
KP_HALF_INLINE void fir16_pass(const uint16_t *__restrict in, uint16_t *__restrict out, const float16x8_t *hv) {
  constexpr int k = TAPS / 2;
  float16x8_t a[G];
  for (int g = 0; g < G; g++) a[g] = vmulq_f16(hv[k], load8h(in + 8 * g));
  for (int t = 0; t < k; t++)
    for (int g = 0; g < G; g++)
      a[g] = vfmaq_f16(a[g], hv[t], vaddq_f16(load8h(in + 8 * g - k + t), load8h(in + 8 * g + k - t)));
  for (int g = 0; g < G; g++) store8h(out + 8 * g, a[g]);
}

// fir() (n a multiple of 8; h: the taps from the first to the middle one)
template <int TAPS>
KP_HALF_CODE void fir16(const uint16_t *__restrict in, uint16_t *__restrict out, const uint16_t *h, int n) {
  float16x8_t hv[TAPS / 2 + 1];
  for (int t = 0; t <= TAPS / 2; t++) hv[t] = dup8h_bits(h[t]);
  int x = 0;
  for (; x + 24 <= n; x += 24) fir16_pass<TAPS, 3>(in + x, out + x, hv);
  for (; x < n; x += 8) fir16_pass<TAPS, 1>(in + x, out + x, hv);
}

KP_HALF_CODE void mix16(const uint16_t *__restrict s, const uint16_t *__restrict ec, const uint16_t *__restrict es,
                        uint16_t *__restrict mr, uint16_t *__restrict mi, int x0, int x1) {
  for (int x = x0; x < x1; x += 8) {
    const float16x8_t v = load8h(s + x);
    store8h(mr + x, vmulq_f16(v, load8h(ec + x)));
    store8h(mi + x, vnegq_f16(vmulq_f16(v, load8h(es + x))));
  }
}

// Eight values, 255 at full, to bytes (truncated and clamped, as byte_of())
KP_HALF_INLINE uint8x8_t bytes16(float16x8_t v) { return vqmovn_u16(vcvtq_u16_f16(v)); }

// A row of w pixels: brightness y from black b by g (g: 255 at white), and colour by its shares of the three
struct Rgb {
  float rv, gu, gv, bu;
};
KP_HALF_INLINE uint8x8x4_t colour_px16(const uint16_t *y, const uint16_t *u, const uint16_t *v, float16x8_t b,
                                       float16x8_t g, float16x8_t rv, float16x8_t gu, float16x8_t gv, float16x8_t bu) {
  const float16x8_t yy = vmulq_f16(vsubq_f16(load8h(y), b), g), uu = load8h(u), vv = load8h(v);
  return {bytes16(vfmaq_f16(yy, vv, rv)), bytes16(vfmaq_f16(vfmaq_f16(yy, uu, gu), vv, gv)),
          bytes16(vfmaq_f16(yy, uu, bu)), vdup_n_u8(255)};
}
KP_HALF_CODE void paint16(uint32_t *row, int w, const uint16_t *y, const uint16_t *u, const uint16_t *v, float black,
                          float gain, const Rgb &c) {
  const float16x8_t b = dup8h(black), g = dup8h(gain);
  const float16x8_t rv = dup8h(c.rv), gu = dup8h(c.gu), gv = dup8h(c.gv), bu = dup8h(c.bu);
  int x = 0;
  for (; x + 8 <= w; x += 8)
    vst4_u8(reinterpret_cast<uint8_t *>(row + x), colour_px16(y + x, u + x, v + x, b, g, rv, gu, gv, bu));
  if (x < w) {
    uint32_t last[8];
    vst4_u8(reinterpret_cast<uint8_t *>(last), colour_px16(y + x, u + x, v + x, b, g, rv, gu, gv, bu));
    std::memcpy(row + x, last, static_cast<size_t>(w - x) * sizeof(uint32_t));
  }
}
KP_HALF_INLINE uint8x8x4_t grey_px16(const uint16_t *y, float16x8_t b, float16x8_t g) {
  const uint8x8_t q = bytes16(vmulq_f16(vsubq_f16(load8h(y), b), g));
  return {q, q, q, vdup_n_u8(255)};
}
KP_HALF_CODE void paint_grey16(uint32_t *row, int w, const uint16_t *y, float black, float gain) {
  const float16x8_t b = dup8h(black), g = dup8h(gain);
  int x = 0;
  for (; x + 8 <= w; x += 8) vst4_u8(reinterpret_cast<uint8_t *>(row + x), grey_px16(y + x, b, g));
  if (x < w) {
    uint32_t last[8];
    vst4_u8(reinterpret_cast<uint8_t *>(last), grey_px16(y + x, b, g));
    std::memcpy(row + x, last, static_cast<size_t>(w - x) * sizeof(uint32_t));
  }
}

// n (a multiple of 8) 32-bit floats as 16-bit
KP_HALF_CODE void to_halves(const float *__restrict f, int n, uint16_t *__restrict h) {
  for (int i = 0; i < n; i += 8) store8h(h + i, load8f(f + i));
}
}  // namespace

// mix() and the low-passes over pixels [x0, x1) (multiples of 8): the whole line with its brightness below the colour
// band (bands()), or a stretch of the colour band alone.
void LineSeparator::colour16(Line &l, int x0, int x1) {
  const int n = _n;
  constexpr int reach = (kCT / 2 + 7) & ~7;
  uint16_t *mr = _mr16.data() + kPad, *mi = _mi16.data() + kPad;
  mix16(l.s16.data() + kPad, _ec16.data(), _es16.data(), mr, mi, std::max(x0 - reach, 0), std::min(x1 + reach, n));
  hold_ends(mr, n, kPad);
  hold_ends(mi, n, kPad);
  fir16<kCT>(mr + x0, l.qr16.data() + x0, _hc16, x1 - x0);
  fir16<kCT>(mi + x0, l.qi16.data() + x0, _hc16, x1 - x0);
  if (x0 == 0 && x1 == n) fir16<kYT>(l.s16.data() + kPad, l.yl16.data(), _hy16, n);
}

// refer()'s turn of the colour band onto the reference
KP_HALF_CODE void LineSeparator::turn16(Line &l) {
  const float16x8_t rr = dup8h(l.rr), ri = dup8h(l.ri), vr = dup8h(l.vr), vi = dup8h(l.vi);
  uint16_t *qr = l.qr16.data(), *qi = l.qi16.data();
  for (int x = 0; x < _n; x += 8) {
    const float16x8_t r = load8h(qr + x), i = load8h(qi + x);
    store8h(qr + x, vfmsq_f16(vmulq_f16(r, rr), i, ri));
    store8h(qi + x, vfmaq_f16(vmulq_f16(r, vr), i, vi));
  }
}

// separate(). Two things are a 16-bit float's: the least the weights' sum is divided as (2^-15: its reciprocal is one
// still; under it the neighbours match by less than a thirtieth, and count for nothing much), and the divide itself,
// by the reciprocal's estimate and one step, which is all of a 16-bit float's precision.
KP_HALF_CODE void LineSeparator::separate16(const Line *up, const Line &mid, const Line *dn) {
  const uint16_t *s = mid.s16.data() + kPad, *qr = mid.qr16.data(), *qi = mid.qi16.data(), *yl = mid.yl16.data();
  const uint16_t *uyl = up ? up->yl16.data() : yl, *uqr = up ? up->qr16.data() : qr, *uqi = up ? up->qi16.data() : qi;
  const uint16_t *dyl = dn ? dn->yl16.data() : yl, *dqr = dn ? dn->qr16.data() : qr, *dqi = dn ? dn->qi16.data() : qi;
  // (a neighbour's weight: (kNone - |difference|) / (kNone - kFull), from 0 to 1, or to 0 for one that is not there)
  constexpr float inv = 1.f / (kNone - kFull);
  const float16x8_t top = dup8h(kNone * inv), slope = dup8h(inv), zero = dup8h(0.f);
  const float16x8_t gu = dup8h(up ? 1.f : 0.f), gd = dup8h(dn ? 1.f : 0.f);
  const float16x8_t half1 = dup8h(0.5f), tiny = dup8h(1.f / 32768), near2 = dup8h(kNear * kNear);
  // (the turn back, twice as large: the colour is taken off the line twice)
  const float16x8_t rr = dup8h(2 * mid.rr), ri = dup8h(2 * mid.ri), vr = dup8h(2 * mid.vr), vi = dup8h(2 * mid.vi);
  const uint16x8_t all = vdupq_n_u16(mid.calm.share > 0 ? 0xffff : 0);
  const float16x8_t one = dup8h(1.f);
  const uint16_t *ec = _ec16.data(), *es = _es16.data();
  uint16_t *__restrict y = _y16.data() + kPad, *__restrict u = _u16.data(), *__restrict v = _v16.data();
  const int n = _n;
  for (int x = 0; x < n; x += 8) {
    const float16x8_t l = load8h(yl + x), cr = load8h(qr + x), ci = load8h(qi + x);
    const float16x8_t wu = vminq_f16(vmaxq_f16(vfmsq_f16(top, vabdq_f16(l, load8h(uyl + x)), slope), zero), gu);
    const float16x8_t wd = vminq_f16(vmaxq_f16(vfmsq_f16(top, vabdq_f16(l, load8h(dyl + x)), slope), zero), gd);
    const float16x8_t m = vmaxq_f16(wu, wd);
    const float16x8_t ur = load8h(uqr + x), ui = load8h(uqi + x), dr = load8h(dqr + x), di = load8h(dqi + x);
    const float16x8_t a0 = vsubq_f16(cr, ur), a1 = vsubq_f16(ci, ui), a2 = vaddq_f16(cr, ur), a3 = vaddq_f16(ci, ui);
    const float16x8_t b0 = vsubq_f16(cr, dr), b1 = vsubq_f16(ci, di), b2 = vaddq_f16(cr, dr), b3 = vaddq_f16(ci, di);
    // (each with near2 in it already)
    const float16x8_t eu = vminq_f16(vfmaq_f16(vfmaq_f16(near2, a0, a0), a1, a1),
                                      vfmaq_f16(vfmaq_f16(near2, a2, a2), a3, a3));
    const float16x8_t ed = vminq_f16(vfmaq_f16(vfmaq_f16(near2, b0, b0), b1, b1),
                                      vfmaq_f16(vfmaq_f16(near2, b2, b2), b3, b3));
    const float16x8_t pu = vmulq_f16(wu, ed), pd = vmulq_f16(wd, eu), ps = vmaxq_f16(vaddq_f16(pu, pd), tiny);
    const float16x8_t w0 = vrecpeq_f16(ps), ws = vmulq_f16(w0, vrecpsq_f16(ps, w0));
    const float16x8_t nr = vmulq_f16(vfmaq_f16(vmulq_f16(pu, ur), pd, dr), ws);
    const float16x8_t ni = vmulq_f16(vfmaq_f16(vmulq_f16(pu, ui), pd, di), ws);
    const float16x8_t hm = vmulq_f16(half1, m);
    const float16x8_t hr = vfmsq_f16(cr, hm, vsubq_f16(cr, nr)), hi = vfmsq_f16(ci, hm, vsubq_f16(ci, ni));
    const float16x8_t ar = vfmaq_f16(vmulq_f16(hi, vr), hr, rr), ai = vfmsq_f16(vmulq_f16(hi, vi), hr, ri);
    store8h(y + x, vfmaq_f16(vfmsq_f16(load8h(s + x), ar, load8h(ec + x)), ai, load8h(es + x)));
    const float16x8_t g = vbslq_f16(all, one, m);
    store8h(u + x, vmulq_f16(hr, g));
    store8h(v + x, vmulq_f16(hi, g));
  }
}

KP_HALF_CODE void LineSeparator::mean_with_above16(bool there) {
  uint16_t *u = _u16.data(), *v = _v16.data(), *pu = _pu16.data(), *pv = _pv16.data();
  const float16x8_t share = dup8h(there ? 0.5f : 0.f);
  for (int x = 0; x < _n; x += 8) {
    const float16x8_t nu = load8h(u + x), nv = load8h(v + x);
    store8h(u + x, vfmaq_f16(nu, share, vsubq_f16(load8h(pu + x), nu)));
    store8h(v + x, vfmaq_f16(nv, share, vsubq_f16(load8h(pv + x), nv)));
    store8h(pu + x, nu);
    store8h(pv + x, nv);
  }
}

KP_HALF_CODE void LineSeparator::size_by_brightness16(const Line &l) {
  constexpr int kStretch = FilterColour::kStretch;
  static_assert(kStretch == 16);
  const float white = 2.5f * l.depth * l.sign, blank = l.blank;
  const float k = 1 / _filter.gain(blank);
  const uint16_t *yl = l.yl16.data() + kPre;
  uint16_t *u = _u16.data() + kPre, *v = _v16.data() + kPre;
  for (int x = 0; x < _w; x += kStretch) {
    const float16x8_t a = load8h(yl + x), b = load8h(yl + x + 8);
    const float32x4_t s = vaddq_f32(vaddq_f32(vcvt_f32_f16(vget_low_f16(a)), vcvt_high_f32_f16(a)),
                                    vaddq_f32(vcvt_f32_f16(vget_low_f16(b)), vcvt_high_f32_f16(b)));
    const float16x8_t size = dup8h(k * _filter.gain(blank + vaddvq_f32(s) * (1.f / kStretch) * white));
    for (int i = 0; i < kStretch; i += 8) {
      store8h(u + x + i, vmulq_f16(load8h(u + x + i), size));
      store8h(v + x + i, vmulq_f16(load8h(v + x + i), size));
    }
  }
}

// draw()'s passes over mid, in colour (up and dn: the lines it is combed with, null: none) or grey
void LineSeparator::draw16(uint32_t *row, const Line *up, const Line &mid, const Line *dn, bool above_col, bool runs_on,
                           BlackWhite bw) {
  const float gain = 255 * bw.gain();
  uint16_t *y = _y16.data() + kPad;
  if (!mid.col) {
    fir16<kLT>(mid.s16.data() + kPad, y, _h316, _n);
    paint_grey16(row, _w, y + kPre, bw.black, gain);
    return;
  }
  separate16(up, mid, dn);
  if (_pal) mean_with_above16(above_col);
  if (mid.calm.share > 0) {  // (sums that run on along the row: in 32-bit, on a noisy signal only)
    to_floats(_u16.data(), _n, _u.data());
    to_floats(_v16.data(), _n, _v.data());
    calm_colour(mid, runs_on);
    to_halves(_u.data(), _n, _u16.data());
    to_halves(_v.data(), _n, _v16.data());
  }
  if (_filter.on()) size_by_brightness16(mid);
  if (_roll) {
    hold_ends(y, _n, kPad);
    fir16<kLT>(y, _yr16.data(), _hl16, _n);
    y = _yr16.data();
  }
  // (yuv_px()'s shares, of the colour as it is on the reference; no larger than a 16-bit float holds)
  const float k = std::max(-255 * mid.k_uv, -30000.f);
  paint16(row, _w, y + kPre, _u16.data() + kPre, _v16.data() + kPre, bw.black, gain,
          Rgb{1.140f * k, -0.395f * k, -0.581f * k, 2.032f * k});
}
#endif


}  // namespace kp
