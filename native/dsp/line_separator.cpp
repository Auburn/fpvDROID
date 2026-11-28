// fpvDROID decoder: a colour separator that works on whole lines. See line_separator.h.
//
// The passes over a line are written out four samples at a time (v4f: NEON on a phone, SSE on a PC): every one of
// them is a plain sum of products with nothing carried from one sample to the next, which is what the per-sample
// chains of picture_filters.cpp cannot be.
#include "line_separator.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "biquad.h"  // v4f

namespace kp {

namespace {

typedef uint32_t v4u __attribute__((vector_size(16)));

inline v4f ld(const float *p) {
  v4f v;
  std::memcpy(&v, p, sizeof v);
  return v;
}
inline void st(float *p, v4f v) { std::memcpy(p, &v, sizeof v); }
inline v4f all(float x) { return v4f{x, x, x, x}; }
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

// An odd-length Kaiser low-pass: -6 dB at fc cycles a sample, 1 at 0.
void lowpass(float *h, int taps, double fc, double beta = 5.0) {
  double v[64], sum = 0;
  for (int i = 0; i < taps; i++) {
    const double r = 2.0 * i / (taps - 1) - 1;
    const double window = bessel_i0(beta * std::sqrt(std::max(0.0, 1 - r * r))) / bessel_i0(beta);
    v[i] = 2 * fc * sinc(2 * fc * (i - taps / 2)) * window;
    sum += v[i];
  }
  for (int i = 0; i < taps; i++) h[i] = static_cast<float>(v[i] / sum);
}

// Each of R, G and B (0..1) to clamp(z * 255, 0, 255) truncated to a byte, as LineDrawer's.
inline v4u byte_of(v4f z) {
  z = z * 255.f;
  z = vmin(vmax(z, all(0.f)), all(255.f));
  return __builtin_convertvector(z, v4u);
}

// in[0 .. n) with its ends held for k entries either side, into pad (n + 2 k): pad + k is in[0]
void held(const float *in, float *pad, int n, int k) {
  for (int i = 0; i < k; i++) pad[i] = in[0];
  std::memcpy(pad + k, in, static_cast<size_t>(n) * sizeof(float));
  for (int i = 0; i < k; i++) pad[k + n + i] = in[n - 1];
}

// out[x] = sum of h[t] in[x + t - TAPS / 2], x in [0, n), n a multiple of 4: in has TAPS / 2 entries before in[0]
// and after in[n - 1]. h is the same from either end, so each pair of taps is one product.
template <int TAPS> inline void fir(const float *in, float *out, const float *h, int n) {
  constexpr int k = TAPS / 2;
  v4f hv[k + 1];
  for (int t = 0; t <= k; t++) hv[t] = all(h[t]);
  for (int x = 0; x < n; x += 4) {
    v4f acc = hv[k] * ld(in + x);
    for (int t = 0; t < k; t++) acc += hv[t] * (ld(in + x - k + t) + ld(in + x + k - t));
    st(out + x, acc);
  }
}

}  // namespace

LineSeparator::LineSeparator(double fs, int width) : _fs(fs), _w(width), _n((kPre + width + kPost + 3) & ~3) {}

void LineSeparator::set_std(const VideoStd &s) {
  const double us = _fs * 1e-6;
  _a0 = (s.window.start_us - kLateUs) * us;
  _step = s.window.width_us * us / _w;
  _wsc = 2 * M_PI * s.fsc / _fs;
  const double fg = _fs / _step;  // the grid's rate
  // the burst (5.3 to 7.8 us after the sync's edge), less what the colour low-pass takes to settle at its ends
  _b0 = kPre + static_cast<int>(std::lround((5.8 + kLateUs - s.window.start_us) / s.window.width_us * _w));
  _b1 = kPre + static_cast<int>(std::lround((7.4 + kLateUs - s.window.start_us) / s.window.width_us * _w));
  // The resampler: a Kaiser-windowed sinc, -6 dB at kEdgeMhz (the grid's Nyquist is 6.8: what lies above would fold
  // back into the picture, and an FM signal's noise is strongest there), for each of kPhases + 1 points between two
  // samples.
  const double fc = kEdgeMhz * 1e6 / _fs, half = kTaps / 2, beta = 6.0;
  _h.assign(static_cast<size_t>(kPhases + 1) * kTaps, 0.f);
  for (int ph = 0; ph <= kPhases; ph++) {
    double v[kTaps], sum = 0;
    for (int t = 0; t < kTaps; t++) {
      const double tau = t - (half - 1) - static_cast<double>(ph) / kPhases;
      const double r = tau / half;
      v[t] = 2 * fc * sinc(2 * fc * tau) * bessel_i0(beta * std::sqrt(std::max(0.0, 1 - r * r))) / bessel_i0(beta);
      sum += v[t];
    }
    for (int t = 0; t < kTaps; t++) _h[static_cast<size_t>(ph) * kTaps + t] = static_cast<float>(v[t] / sum);
  }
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
  const size_t padded = static_cast<size_t>(_n + 2 * kPad);
  for (auto *a : {&_pad, &_mr, &_mi, &_y, &_su, &_sv}) a->assign(padded, 0.f);
  for (auto *a : {&_u, &_v, &_cu, &_cv}) a->assign(_n, 0.f);
  _in.assign(static_cast<size_t>(_n * _step) + 4 * kTaps, 0.f);
  _calm_run = false;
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
}

std::optional<LineSeparator::Burst> LineSeparator::take(Line &l, const SampleRings &R, double ls, float sign,
                                                        float tip, float blank) {
  l.have = l.col = false;
  const int n = _n;
  const double base = ls + _a0 - kPre * _step;  // the line's first sample
  const int64_t first = static_cast<int64_t>(std::floor(base)) - (kTaps / 2 - 1);
  const int64_t last = static_cast<int64_t>(std::floor(base + (n - 1) * _step)) + kTaps / 2 + 1;
  if (first < 0 || !R.has(first, last) || blank - tip <= 0) return std::nullopt;
  // the ring's stretch in one piece
  const size_t span = static_cast<size_t>(last - first + 1);
  if (_in.size() < span) _in.resize(span);
  {
    const size_t i = static_cast<size_t>(first) & R.mask, part = std::min(span, R.kSize - i);
    std::memcpy(_in.data(), R.luma.data() + i, part * sizeof(float));
    std::memcpy(_in.data() + part, R.luma.data(), (span - part) * sizeof(float));
  }
  for (auto *a : {&l.s, &l.qr, &l.qi, &l.yl})
    if (static_cast<int>(a->size()) != n) a->assign(n, 0.f);
  // onto the pixel grid, 0 at blanking and 1 at white: each pixel kTaps of the stream's samples round it, by the
  // weights for where between two samples it falls
  const float kn = sign / (2.5f * (blank - tip)), off = blank;
  float *s = l.s.data();
  const float *tab = _h.data();
  const int64_t off0 = first + (kTaps / 2 - 1);  // the stream sample that is _in[0], and the taps before a point
  for (int x = 0; x < n; x++) {
    const double p = base + x * _step;
    const int64_t i0 = static_cast<int64_t>(p);
    const int ph = static_cast<int>((p - static_cast<double>(i0)) * kPhases + 0.5);
    const float *h = tab + static_cast<size_t>(ph) * kTaps, *in = _in.data() + (i0 - off0);
    const v4f a = ld(h) * ld(in) + ld(h + 4) * ld(in + 4) + ld(h + 8) * ld(in + 8) + ld(h + 12) * ld(in + 12);
    s[x] = ((a[0] + a[1]) + (a[2] + a[3]) - off) * kn;
  }
  // against the subcarrier, and low-passed: the colour band at baseband
  float *mr = _mr.data() + kPad, *mi = _mi.data() + kPad;
  const float *ec = _ec.data(), *es = _es.data();
  for (int x = 0; x < n; x += 4) {
    const v4f sv = ld(s + x);
    st(mr + x, sv * ld(ec + x));
    st(mi + x, -sv * ld(es + x));
  }
  for (int i = 0; i < kPad; i++) {
    mr[-1 - i] = mr[0], mi[-1 - i] = mi[0];
    mr[n + i] = mr[n - 1], mi[n + i] = mi[n - 1];
  }
  fir<kCT>(mr, l.qr.data(), _hc, n);
  fir<kCT>(mi, l.qi.data(), _hc, n);
  // brightness below the colour band
  held(s, _pad.data(), n, kPad);
  fir<kYT>(_pad.data() + kPad, l.yl.data(), _hy, n);
  l.ph0 = std::remainder(_wsc * base, 2 * M_PI);
  // the burst, against an oscillator whose phase is 0 at sample 0, in MHz
  float br = 0, bi = 0;
  const float *qr = l.qr.data(), *qi = l.qi.data();
  for (int x = _b0; x < _b1; x++) br += qr[x], bi += qi[x];
  const float cnt = static_cast<float>(_b1 - _b0);
  br /= cnt, bi /= cnt;
  float var = 0;
  for (int x = _b0; x < _b1; x++) var += (qr[x] - br) * (qr[x] - br) + (qi[x] - bi) * (qi[x] - bi);
  const float c = static_cast<float>(std::cos(l.ph0)), sn = static_cast<float>(std::sin(l.ph0));
  const float mhz = 2.5f * (blank - tip);
  l.have = true;
  return Burst{std::complex<float>(br * c + bi * sn, bi * c - br * sn) * mhz, var / cnt * mhz * mhz};
}

void LineSeparator::refer(Line &l, double phase, float mag, bool col, Calm calm, float depth) {
  l.col = col && l.have;
  l.calm = calm.share;
  l.calm_half = std::min(calm.cells * kCalmCell + kCalmCell / 2, kPad);  // (cells, in pixels)
  const double a = -(l.ph0 + phase);
  l.rr = static_cast<float>(std::cos(a));
  l.ri = static_cast<float>(std::sin(a));
  l.k_uv = 0.215f * 2.5f * depth / std::max(mag, 1e-6f);  // (the burst's size is in MHz, the line in black to white)
  if (!l.col) return;
  const v4f rr = all(l.rr), ri = all(l.ri);
  float *qr = l.qr.data(), *qi = l.qi.data();
  for (int x = 0; x < _n; x += 4) {
    const v4f r = ld(qr + x), i = ld(qi + x);
    st(qr + x, r * rr - i * ri);
    st(qi + x, r * ri + i * rr);
  }
}

void LineSeparator::draw(uint32_t *row, const Line *up, const Line &mid, const Line *dn, bool first) {
  const int n = _n, w = _w;
  if (!mid.have) {
    for (int x = 0; x < w; x++) row[x] = 0xff000000u;
    _calm_run = false;
    return;
  }
  float *y = _y.data() + kPad;
  if (!mid.col) {  // no colour: the line through 3 MHz, grey
    held(mid.s.data(), _pad.data(), n, kPad);
    fir<kLT>(_pad.data() + kPad, y, _h3, n);
    for (int x = 0; x < w; x++) {
      const float z = std::min(std::max(y[kPre + x] * 255.f, 0.f), 255.f);
      const uint32_t q = static_cast<uint32_t>(z);
      row[x] = 0xff000000u | q << 16 | q << 8 | q;
    }
    _calm_run = false;
    return;
  }
  const float *s = mid.s.data(), *qr = mid.qr.data(), *qi = mid.qi.data(), *yl = mid.yl.data();
  // (a neighbour that is not there: the line itself, at no weight)
  const float *uyl = up ? up->yl.data() : yl, *uqr = up ? up->qr.data() : qr, *uqi = up ? up->qi.data() : qi;
  const float *dyl = dn ? dn->yl.data() : yl, *dqr = dn ? dn->qr.data() : qr, *dqi = dn ? dn->qi.data() : qi;
  const v4f gu = all(up ? 1.f : 0.f), gd = all(dn ? 1.f : 0.f), none = all(kNone), inv = all(1.f / (kNone - kFull));
  const v4f zero = all(0.f), one = all(1.f), half = all(0.5f), two = all(2.f), tiny = all(1e-12f);
  const v4f near2 = all(kNear * kNear);
  const v4f rr = all(mid.rr), ri = all(mid.ri);
  const float *ec = _ec.data(), *es = _es.data();
  float *u = _u.data(), *v = _v.data();
  const bool calm = mid.calm > 0;
  for (int x = 0; x < n; x += 4) {
    const v4f l = ld(yl + x), cr = ld(qr + x), ci = ld(qi + x);
    // each neighbour as far as its brightness below the colour band matches the line's
    const v4f wu = gu * vmin(vmax((none - vabs(l - ld(uyl + x))) * inv, zero), one);
    const v4f wd = gd * vmin(vmax((none - vabs(l - ld(dyl + x))) * inv, zero), one);
    const v4f m = vmax(wu, wd);
    // ... and of the two, more of the one whose colour band is nearer to this line's the same way round (the same
    // colour) or the other way round (the same brightness detail). Where the colour changes from one line to the
    // next and the brightness does not, that is the neighbour on this line's side of the change: the other one's
    // colour would leave a row of dots in the brightness. (kNear: within that of each other they count alike.)
    const v4f ur = ld(uqr + x), ui = ld(uqi + x), dr = ld(dqr + x), di = ld(dqi + x);
    const v4f eu = vmin((cr - ur) * (cr - ur) + (ci - ui) * (ci - ui), (cr + ur) * (cr + ur) + (ci + ui) * (ci + ui));
    const v4f ed = vmin((cr - dr) * (cr - dr) + (ci - di) * (ci - di), (cr + dr) * (cr + dr) + (ci + di) * (ci + di));
    const v4f pu = wu * (ed + near2), pd = wd * (eu + near2), ws = one / vmax(pu + pd, tiny);
    const v4f nr = (pu * ur + pd * dr) * ws, ni = (pu * ui + pd * di) * ws;
    const v4f hr = cr - half * m * (cr - nr), hi = ci - half * m * (ci - ni);
    // brightness: the line less that colour put back on the subcarrier (off the reference again first)
    const v4f ar = hr * rr + hi * ri, ai = hi * rr - hr * ri;
    st(y + x, ld(s + x) - two * (ar * ld(ec + x) - ai * ld(es + x)));
    // colour, faded where neither neighbour matches (a calm line's is not: it is smoothed below)
    const v4f g = calm ? one : m;
    st(u + x, hr * g);
    st(v + x, hi * g);
  }
  if (calm) {
    // the mean over calm_half pixels either side, and of that only the share `calm` this line's: the rest what the
    // rows above had
    float *pu = _su.data(), *pv = _sv.data();
    held(u, pu, n, kPad);
    held(v, pv, n, kPad);
    const int hw = mid.calm_half;
    const float k = 1.f / (2 * hw + 1), share = _calm_run && !first ? mid.calm : 1.f;
    float au = 0, av = 0;
    for (int i = kPad - hw; i <= kPad + hw; i++) au += pu[i], av += pv[i];  // pixels -hw .. hw of x = 0
    float *cu = _cu.data(), *cv = _cv.data();
    for (int x = 0; x < n; x++) {
      cu[x] += share * (au * k - cu[x]);
      cv[x] += share * (av * k - cv[x]);
      u[x] = cu[x];
      v[x] = cv[x];
      if (x + 1 == n) break;
      au += pu[kPad + x + hw + 1] - pu[kPad + x - hw];
      av += pv[kPad + x + hw + 1] - pv[kPad + x - hw];
    }
    _calm_run = true;
  } else {
    _calm_run = false;
  }
  if (_roll) {
    for (int i = 0; i < kPad; i++) y[-1 - i] = y[0], y[n + i] = y[n - 1];
    fir<kLT>(y, _pad.data(), _hl, n);
    y = _pad.data();
  }
  const v4f k_uv = all(-mid.k_uv);
  const float *yp = y + kPre, *up_ = u + kPre, *vp = v + kPre;
  int x = 0;
  for (; x + 4 <= w; x += 4) {
    const v4f yy = ld(yp + x), uu = ld(up_ + x) * k_uv, vv = ld(vp + x) * k_uv;
    const v4u px = 0xff000000u | byte_of(yy + 2.032f * uu) << 16 | byte_of(yy - 0.395f * uu - 0.581f * vv) << 8 |
                   byte_of(yy + 1.140f * vv);
    std::memcpy(row + x, &px, sizeof px);
  }
  for (; x < w; x++) {
    const float yy = yp[x], uu = up_[x] * -mid.k_uv, vv = vp[x] * -mid.k_uv;
    const auto b8 = [](float z) { return static_cast<uint32_t>(std::min(std::max(z * 255.f, 0.f), 255.f)); };
    row[x] = 0xff000000u | b8(yy + 2.032f * uu) << 16 | b8(yy - 0.395f * uu - 0.581f * vv) << 8 | b8(yy + 1.140f * vv);
  }
}

}  // namespace kp
