// fpvDROID front end, demod()'s half: IQ at the stream's rate in, discriminator output (MHz) out. See video.h.
// fpvDROID: block-wise and branch-free so the compiler vectorises it (the spike's per-sample loop used a whole
// phone core at 40 MS/s). Per chunk of <= kTab samples: DC removal (block mean, smoothed), mix by a
// precomputed rotation table, halfband /2 over the even and the odd places of the mixed samples (arrays of their
// own, which the mixer fills, each with the places before the chunk in front), the channel filter while the sync
// is noisy (channel_filter.h), discriminator.
#include <algorithm>
#include <cmath>
#include <cstring>

#include "channel_filter.h"
#include "half.h"
#include "sums.h"
#include "vec.h"
#include "video.h"

#if defined(__aarch64__) && defined(__linux__)
#include <sys/auxv.h>
#endif

namespace kp {

// ---- Half: the 40 MS/s mixer and halfband in 16-bit floats (video.h, FrontEnd::has_half) -------------------------
// As HDZero's resampler (hdz/resample.cpp): NEON's FP16 instructions, in functions of their own that only a core
// with them runs (half.h). The samples come in as 32-bit floats (the radio's, in ADC steps: a 16-bit float holds
// them to 1 part in 2048, about what the ADC itself resolves); the halfband's output stays 16-bit into the channel
// filter (ChannelFilter::run16), which gives the discriminator 32-bit floats, or without the filter is made 32-bit
// here.
bool FrontEnd::has_half() {
#if defined(__aarch64__) && defined(__linux__)
  constexpr unsigned long fphp = 1ul << 9, asimdhp = 1ul << 10;  // <asm/hwcap.h>: FP16, scalar and vector
  return (getauxval(AT_HWCAP) & (fphp | asimdhp)) == (fphp | asimdhp);
#elif defined(__aarch64__) && defined(__ARM_FEATURE_FP16_VECTOR_ARITHMETIC)
  return true;
#else
  return false;
#endif
}

#if defined(__aarch64__)
namespace {
using namespace half;

// The mixer for `pairs` (a multiple of 8) pairs of samples from x (I, Q, I, Q, ...: an even place, then the odd one
// after it), less (dr, di): the even ones by (pr, pi) step^i into (ar, ai), the odd ones by half that into (br, bi).
// The rotation table's entries for the pairs' even and odd samples: (ter, tei), (tor, toi).
KP_HALF_CODE void mix_half(const float *__restrict x, int pairs, const uint16_t *__restrict ter,
                           const uint16_t *__restrict tei, const uint16_t *__restrict tor,
                           const uint16_t *__restrict toi, float dr, float di, float pr, float pi,
                           uint16_t *__restrict ar, uint16_t *__restrict ai, uint16_t *__restrict br,
                           uint16_t *__restrict bi) {
  const float16x8_t vdr = dup8h(dr), vdi = dup8h(di), vpr = dup8h(pr), vpi = dup8h(pi);
  const float16x8_t vhr = dup8h(0.5f * pr), vhi = dup8h(0.5f * pi);
  for (int p = 0; p < pairs; p += 8) {
    // (lanes: I even, Q even, I odd, Q odd)
    const float32x4x4_t u = vld4q_f32(x + 4 * p), v = vld4q_f32(x + 4 * p + 16);
    const float16x8_t xr = vsubq_f16(vcvt_high_f16_f32(vcvt_f16_f32(u.val[0]), v.val[0]), vdr);
    const float16x8_t xi = vsubq_f16(vcvt_high_f16_f32(vcvt_f16_f32(u.val[1]), v.val[1]), vdi);
    const float16x8_t zr = vsubq_f16(vcvt_high_f16_f32(vcvt_f16_f32(u.val[2]), v.val[2]), vdr);
    const float16x8_t zi = vsubq_f16(vcvt_high_f16_f32(vcvt_f16_f32(u.val[3]), v.val[3]), vdi);
    const float16x8_t ur = load8h(ter + p), ui = load8h(tei + p), wr = load8h(tor + p), wi = load8h(toi + p);
    const float16x8_t c = vfmsq_f16(vmulq_f16(vpr, ur), vpi, ui), s = vfmaq_f16(vmulq_f16(vpr, ui), vpi, ur);
    store8h(ar + p, vfmsq_f16(vmulq_f16(xr, c), xi, s));
    store8h(ai + p, vfmaq_f16(vmulq_f16(xr, s), xi, c));
    const float16x8_t c1 = vfmsq_f16(vmulq_f16(vhr, wr), vhi, wi), s1 = vfmaq_f16(vmulq_f16(vhr, wi), vhi, wr);
    store8h(br + p, vfmsq_f16(vmulq_f16(zr, c1), zi, s1));
    store8h(bi + p, vfmaq_f16(vmulq_f16(zr, s1), zi, c1));
  }
}

// The halfband: f[j] (16-bit) for j < ny (and on to the next multiple of 32: the arrays have room), from the even
// places e (output j's window: e[j .. j + 11]) and the halved odd ones c (its centre: c[j]), with the even taps h.
// 32 outputs a pass, four vectors of eight side by side: 36 loads of e for 32 outputs.
constexpr int kHalfEven = 12;  // the halfband's even taps (FrontEnd::kHb / 2 + 1)
KP_HALF_CODE void halfband_half(const uint16_t *__restrict e, const uint16_t *__restrict c, uint16_t *__restrict f,
                                int ny, const uint16_t *h) {
  float16x8_t hv[kHalfEven];
  for (int t = 0; t < kHalfEven; t++) hv[t] = vreinterpretq_f16_u16(vdupq_n_u16(h[t]));
  for (int j = 0; j < ny; j += 32) {
    float16x8_t a0 = load8h(c + j), a1 = load8h(c + j + 8), a2 = load8h(c + j + 16), a3 = load8h(c + j + 24);
    for (int t = 0; t < kHalfEven; t++) {
      a0 = vfmaq_f16(a0, hv[t], load8h(e + j + t));
      a1 = vfmaq_f16(a1, hv[t], load8h(e + j + 8 + t));
      a2 = vfmaq_f16(a2, hv[t], load8h(e + j + 16 + t));
      a3 = vfmaq_f16(a3, hv[t], load8h(e + j + 24 + t));
    }
    store8h(f + j, a0);
    store8h(f + j + 8, a1);
    store8h(f + j + 16, a2);
    store8h(f + j + 24, a3);
  }
}
}  // namespace

// One chunk of m samples through Half's mixer and halfband, as demod()'s 32-bit path does it (the same arrays' layout,
// _phase the same): its outputs, 16-bit, into _y16r, _y16i after the channel filter's room. Returns how many.
int FrontEnd::halve16(const cf *xs, int m, float dr, float di, float pr, float pi) {
  static_assert(kHb / 2 + 1 == kHalfEven);
  constexpr int E = kHb / 2, P = ChannelFilter::kHistory;
  const int j0 = _phase;
  uint16_t *er = _er16.data(), *ei = _ei16.data(), *cr = _cr16.data(), *ci = _ci16.data();
  const float *tr = _tr.data(), *ti = _ti.data();
  const float hr = 0.5f * pr, hi = 0.5f * pi;
  // (one sample in 32-bit floats, rounded at the end: where a chunk starts or ends between pairs, and the last few)
  const auto mix1 = [=](int i, float rr, float ri, uint16_t &r, uint16_t &q) {
    const float xr = xs[i].real() - dr, xi = xs[i].imag() - di;
    const float c = rr * tr[i] - ri * ti[i], s = rr * ti[i] + ri * tr[i];
    r = to16(xr * c - xi * s);
    q = to16(xr * s + xi * c);
  };
  if (j0) mix1(0, hr, hi, cr[E - 1], ci[E - 1]);
  const int pairs = (m - j0) / 2, whole = pairs & ~7;
  // the table's entries for the pairs' even samples and their odd ones (j0 = 1: the even samples are the table's odd
  // places, the odd ones its even places from the next on)
  const uint16_t *ter = j0 ? _to_r16.data() : _te_r16.data(), *tei = j0 ? _to_i16.data() : _te_i16.data();
  const uint16_t *tor = j0 ? _te_r16.data() + 1 : _to_r16.data(), *toi = j0 ? _te_i16.data() + 1 : _to_i16.data();
  mix_half(reinterpret_cast<const float *>(xs + j0), whole, ter, tei, tor, toi, dr, di, pr, pi, er + E, ei + E, cr + E,
           ci + E);
  for (int p = whole; p < pairs; p++) {
    mix1(j0 + 2 * p, pr, pi, er[E + p], ei[E + p]);
    mix1(j0 + 2 * p + 1, hr, hi, cr[E + p], ci[E + p]);
  }
  if ((m - j0) & 1) mix1(m - 1, pr, pi, er[E + pairs], ei[E + pairs]);
  const int ny = (m - j0 + 1) / 2;
  halfband_half(er, cr + kHb / 4, _y16r.data() + P, ny, _h16);
  halfband_half(ei, ci + kHb / 4, _y16i.data() + P, ny, _h16);
  _phase = j0 + 2 * ny - m;
  for (uint16_t *v : {er, ei, cr, ci}) std::memmove(v, v + ny, E * sizeof(uint16_t));
  return ny;
}
#endif

void FrontEnd::set_shift(double s) {
  _shift = s;
  tune(_shift + (_chan ? _chan->centre() : 0.f) * 1e6);
}

// The mixer brings hz to 0.
void FrontEnd::tune(double hz) {
  _tr.resize(kTab);
  _ti.resize(kTab);
  for (int i = 0; i < kTab; i++) {
    const double a = -2 * M_PI * hz / _fs_in * i;
    _tr[i] = static_cast<float>(std::cos(a));
    _ti[i] = static_cast<float>(std::sin(a));
  }
  const double a = -2 * M_PI * hz / _fs_in * kTab;
  _stepN = cf(static_cast<float>(std::cos(a)), static_cast<float>(std::sin(a)));
  _rot = cf(1, 0);
#if defined(__aarch64__)
  if (_half) {  // the table's even and odd places apart, as 16-bit floats (and 8 more of each: mix_half reads ahead)
    const int n2 = kTab / 2 + 8;
    for (auto *v : {&_te_r16, &_te_i16, &_to_r16, &_to_i16}) v->resize(n2);
    for (int p = 0; p < n2; p++)
      for (int o = 0; o < 2; o++) {
        const double b = -2 * M_PI * hz / _fs_in * (2 * p + o);
        (o ? _to_r16 : _te_r16)[p] = half::to16(static_cast<float>(std::cos(b)));
        (o ? _to_i16 : _te_i16)[p] = half::to16(static_cast<float>(std::sin(b)));
      }
  }
#endif
}

namespace {
// Branch-free atan2 (a polynomial, max error ~1e-4 rad) so the discriminator's loops vectorise. In three steps,
// each a loop of its own there: the ratio of the smaller of |x| and |y| to the larger (the divide), that ratio's
// angle (the polynomial), and the angle put where (x, y) is, times k.
struct Atan {
  float p3, p2, p1, half_pi, pi, tiny;
};
// (Read from memory once a call, which volatile sees to: as literals in the loops, each is made again from an
// integer at every pass on arm64, six instructions more for four outputs.)
const volatile Atan kAtan = {-0.0464964749f, 0.15931422f, -0.327622764f, 1.57079637f, 3.14159274f, 1e-20f};
inline float atan_ratio(float y, float x, const Atan &c) {
  const float ax = std::fabs(x), ay = std::fabs(y);
  const float mx = ax > ay ? ax : ay, mn = ax > ay ? ay : ax;
  return mn / (mx + c.tiny);
}
inline float atan_small(float a, const Atan &c) {
  const float s = a * a;
  return ((c.p3 * s + c.p2) * s + c.p1) * s * a + a;
}
// (under the x axis the angle is the other way: times -k there, which is the angle negated and then times k to
// the bit, and one operation less)
inline float atan_place(float r, float y, float x, float k, const Atan &c) {
  r = std::fabs(y) > std::fabs(x) ? c.half_pi - r : r;
  r = x < 0 ? c.pi - r : r;
  return r * (y < 0 ? -k : k);
}
// atan2(y, x) k, the three steps for one output
inline float atan2_bf(float y, float x, float k, const Atan &c) {
  return atan_place(atan_small(atan_ratio(y, x, c), c), y, x, k, c);
}
}  // namespace

void FrontEnd::demod(const cf *xs, size_t n, std::vector<float> &out) {
  // One output a sample, or at 40 MS/s one for each even place of the halfband's windows among the n (the first of
  // those is sample _phase). Sized once, and not emptied first: a vector that comes in this long, as the radio's
  // blocks do (their buffers go round, decode_queue.h), is then not filled with zeros ahead of the discriminator's
  // own writes. (Grown chunk by chunk from nothing, it would be 16 KiB of zeros a bank.)
  out.resize(_decimate ? (n + 1 - static_cast<size_t>(_phase)) / 2 : n);
  float *d = out.data();
  // the channel filter as decode() last wanted it: its middle goes to 0 (the mixer), and comes back onto the
  // discriminator's output below
  if (_chan && _chan->retune()) tune(_shift + _chan->centre() * 1e6);
  const float centre = _chan ? _chan->centre() : 0.f;
  const float k = static_cast<float>(_fs_out / (2 * M_PI) / 1e6);  // rad/sample -> MHz
  const Atan at = {kAtan.p3, kAtan.p2, kAtan.p1, kAtan.half_pi, kAtan.pi, kAtan.tiny};
  // The channel filter wants room for its history in front of each chunk it is given: in front of the mixed samples,
  // or at 40 MS/s of the decimated ones.
  constexpr int P = ChannelFilter::kHistory;
  constexpr int E = kHb / 2;  // the halfband's history: so many even places before a chunk, and as many odd ones
  // (the arrays' room in front is made from the halfband's length, in the constructor: enough for the channel
  // filter's history while that filter has no more taps than the halfband)
  static_assert(P <= kHb - 1);
  while (n > 0) {
    const int m = static_cast<int>(std::min<size_t>(n, kTab));
    // DC: block mean, smoothed across blocks (the adapter's DC line)
    float sr = 0, si = 0;
    for (int i = 0; i < m; i++) {
      sr += xs[i].real();
      si += xs[i].imag();
    }
    _dc += (cf(sr / m, si / m) - _dc) * 0.3f;
    const float dr = _dc.real(), di = _dc.imag();
    const float pr = _rot.real(), pi = _rot.imag();
    const float *tr = _tr.data(), *ti = _ti.data();
    // mix (and at 40 MS/s halfband /2), then the discriminator
    const float *yr, *yi;  // what the discriminator reads: the mixed samples, or every other one filtered
    bool filtered = false;  // (Half: the channel filter has had them already)
    float *fr, *fq;        // ... with the channel filter's room in front
    int ny;
    if (!_decimate) {
      fr = _wr.data(), fq = _wi.data();
      float *wr = fr + P, *wi = fq + P;
      for (int i = 0; i < m; i++) {
        const float xr = xs[i].real() - dr, xi = xs[i].imag() - di;
        const float cr = pr * tr[i] - pi * ti[i], ci = pr * ti[i] + pi * tr[i];  // rot * step^i
        wr[i] = xr * cr - xi * ci;
        wi[i] = xr * ci + xi * cr;
      }
      yr = wr, yi = wi;
      ny = m;
#if defined(__aarch64__)
    } else if (_half) {
      // the halfband's 16-bit output straight into the channel filter's 16-bit run, which gives out 32-bit; or
      // without the filter, made 32-bit here
      ny = halve16(xs, m, dr, di, pr, pi);
      fr = _yr.data(), fq = _yi.data();
      yr = fr + P, yi = fq + P;
      if (_chan && ny > 0) {
        _chan->look16(_y16r.data() + P, _y16i.data() + P, ny);
        const ChannelFilter::Stream f = _chan->run16(_y16r.data(), _y16i.data(), ny);
        yr = f.r, yi = f.q;
        filtered = true;
      } else {
        half::to_floats(_y16r.data() + P, ny, fr + P);
        half::to_floats(_y16i.data() + P, ny, fq + P);
      }
#endif
    } else {
      // Output j's window starts at the stream's sample j0 + 2 j, counted from kHb - 1 before this chunk. The filter
      // is zero at its odd places but the centre (0.5): the even and the odd places are straight arrays of their
      // own, so that four outputs go at a time (vec.h), each through the same arithmetic as one alone. The mixer
      // writes each sample to its place in them (one array taken apart afterwards would put every sample through
      // the cache once more: a tenth of this function on the LG G7). In front of each array are its E places before
      // the chunk. The odd places are kept at half their size, which is all the filter does with them (its centre
      // tap): they are mixed with a rotation half as long, and half of a float is exact, so each is half of the
      // mixed sample to the last bit.
      // (From kepyur, gilankpam/kepyur 3c9f51d, which also adds the taps that are the same from either end before
      // multiplying: half the multiplies, but other sums.)
      const int j0 = _phase;
      float *er = _er.data(), *ei = _ei.data(), *cr = _cr.data(), *ci = _ci.data();
      const float hr = 0.5f * pr, hi = 0.5f * pi;
      const auto mix = [=](int i, float rr, float ri, float &r, float &q) {  // sample i by (rr, ri) * step^i
        const float xr = xs[i].real() - dr, xi = xs[i].imag() - di;
        const float c = rr * tr[i] - ri * ti[i], s = rr * ti[i] + ri * tr[i];
        r = xr * c - xi * s;
        q = xr * s + xi * c;
      };
      // (a chunk that starts at an odd place: that sample is the last of the odd places in front)
      if (j0) mix(0, hr, hi, cr[E - 1], ci[E - 1]);
      const int pairs = (m - j0) / 2;  // an even place and the odd one after it
      {
        const cf *x = xs + j0;
        const float *ur = tr + j0, *ui = ti + j0;
        float *ar = er + E, *ai = ei + E, *br = cr + E, *bi = ci + E;
        // (g++ first wants a test for overlap of each pair of this loop's seven arrays, eighteen tests where it
        // allows itself ten, and then takes the loop a sample at a time, which cost the desktop tools a tenth of
        // this function: told that none overlap. clang, which builds the phone's and the web's libraries, makes
        // its own tests and is told nothing.)
        // (The mixer is written out here, as in the 20 MS/s loop, not called. As one inline function for all of
        // them, this loop compiled differently with every compiler, and with the sample taken by value clang for
        // x86 no longer made it four wide.)
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC ivdep
#endif
        for (int p = 0; p < pairs; p++) {  // (mix, for two samples)
          const float xr = x[2 * p].real() - dr, xi = x[2 * p].imag() - di;
          const float c = pr * ur[2 * p] - pi * ui[2 * p], s = pr * ui[2 * p] + pi * ur[2 * p];
          ar[p] = xr * c - xi * s;
          ai[p] = xr * s + xi * c;
          const float zr = x[2 * p + 1].real() - dr, zi = x[2 * p + 1].imag() - di;
          const float c1 = hr * ur[2 * p + 1] - hi * ui[2 * p + 1], s1 = hr * ui[2 * p + 1] + hi * ur[2 * p + 1];
          br[p] = zr * c1 - zi * s1;
          bi[p] = zr * s1 + zi * c1;
        }
      }
      if ((m - j0) & 1) mix(m - 1, pr, pi, er[E + pairs], ei[E + pairs]);  // (a last even place without its odd one)
      ny = (m - j0 + 1) / 2;  // even places in this chunk: windows that end inside it
      fr = _yr.data(), fq = _yi.data();
      // (the taps as locals: read from _h in the loop they are loaded again after every store, which for all the
      // compiler knows may have changed them: twelve loads more for every four outputs on arm64)
      v4f hv[kHb / 2 + 1];
      for (int t = 0; t <= kHb / 2; t++) hv[t] = all4(_h[2 * t]);
      // kHbGroups groups of four outputs a pass, I and then Q. A group's windows are those of the group before it
      // four places on, so most of what it reads another group of the pass reads too, and is loaded once: 28
      // loads for 16 outputs where group by group it is 52. A phone's core does about one 128-bit load or
      // multiply-add a cycle (LG G7), so group by group the loads are half of this loop: 50 cycles for four outputs
      // of I and Q, 36 this way. (Past ny the last pass works on what the arrays held, and its outputs there are
      // not used.)
      const auto half = [&hv](const float *e, const float *c, float *f) {  // (c: the odd places, the centres)
        KP_SUMS_AS_WRITTEN
        v4f a[kHbGroups];
        for (int g = 0; g < kHbGroups; g++) a[g] = load4(c + 4 * g);
        for (int t = 0; t <= kHb / 2; t++)
          for (int g = 0; g < kHbGroups; g++) a[g] += hv[t] * load4(e + 4 * g + t);
        for (int g = 0; g < kHbGroups; g++) store4(f + 4 * g, a[g]);
      };
      for (int j = 0; j < ny; j += 4 * kHbGroups) {
        half(er + j, cr + j + kHb / 4, fr + P + j);
        half(ei + j, ci + j + kHb / 4, fq + P + j);
      }
      yr = fr + P, yi = fq + P;
      _phase = j0 + 2 * ny - m;  // where the next window starts, relative to the next chunk
      // each array's last E places go in front for the next chunk (of the odd ones the last is then one past those
      // written when that chunk starts at an odd place: its first sample goes there)
      for (float *v : {er, ei, cr, ci}) std::memmove(v, v + ny, E * sizeof(float));
    }
    _rot *= _stepN;
    if (m < kTab) {  // a short chunk: the next one starts at step^m, not step^kTab
      _rot = cf(pr, pi) * cf(tr[m], ti[m]);
    }
    _rot /= std::abs(_rot);
    // ... or with the channel filter what that makes of them
    if (_chan && ny > 0 && !filtered) {
      _chan->look(fr + P, fq + P, ny);  // (now and then, the spectrum: where the carrier goes)
      const ChannelFilter::Stream f = _chan->run(fr, fq, ny);
      yr = f.r;
      yi = f.q;
    }
    float lr = _prev.real(), li = _prev.imag();
    if (ny > 0) {
      d[0] = atan2_bf(yi[0] * lr - yr[0] * li, yr[0] * lr + yi[0] * li, k, at);
      // The rest a block at a time, in three loops: each sample times the conjugate of the one before and that
      // product's ratio (atan_ratio), the ratios' angles (atan_small), the angles in place and in MHz
      // (atan_place). In one loop, an output's operations hang on each other in a row some 75 cycles long on a
      // phone's core, with the divide in the middle, and the core has to get through it before it can begin the
      // next four outputs (LG G7: 59 cycles for four outputs; in two loops 44, in three 38).
      constexpr int kBlock = 128;
      float re[kBlock], im[kBlock], ratio[kBlock];
      for (int b = 1; b < ny; b += kBlock) {
        const int nb = std::min(kBlock, ny - b);
        const float *r = yr + b, *q = yi + b;
        for (int i = 0; i < nb; i++) {
          re[i] = r[i] * r[i - 1] + q[i] * q[i - 1];
          im[i] = q[i] * r[i - 1] - r[i] * q[i - 1];
          ratio[i] = atan_ratio(im[i], re[i], at);
        }
        for (int i = 0; i < nb; i++) ratio[i] = atan_small(ratio[i], at);
        float *o = d + b;
        for (int i = 0; i < nb; i++) o[i] = atan_place(ratio[i], im[i], re[i], k, at);
      }
      _prev = cf(yr[ny - 1], yi[ny - 1]);
      if (centre != 0)
        for (int j = 0; j < ny; j++) d[j] += centre;
    }
    d += ny;
    xs += m;
    n -= m;
  }
}

}  // namespace kp
