// SPDX-License-Identifier: GPL-2.0-or-later
#include "phy.h"
#include "fastmath.h"

#include <chrono>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <future>

namespace ar8030 {
namespace {

using cf = std::complex<float>;
constexpr double kPi = 3.14159265358979323846;
constexpr int kFft = 512, kPrefix = 32, kSymbol = kFft + kPrefix, kSymbols = 27, kPreamble = 1010, kSearch = 40;
constexpr int kStep = 100;                        // samples (5 us) a power reading is over
// The resampler: 7 out for every 25 in (20 MS/s to 5.6, or a 10 MHz link's 40 to 11.2), or 14 (its 20 to 11.2).
// Either way the two rates share 140 or 280 MS/s, and the filter there is the same.
constexpr int kDown = 25, kHalf = 250;
constexpr size_t kLevels = 20000;                 // 100 ms of power readings
constexpr int kSlopes = 401;                      // tilts tried against the pilots, kSlopeStep radians a tone apart
constexpr double kSlopeStep = 5e-5;
// 10 MHz
constexpr int kFft10 = 1024, kPrefix10 = 64, kSymbol10 = kFft10 + kPrefix10, kPreamble10 = 2020, kSearch10 = 80;
constexpr double kSpacing = 5.6e6 / kFft;  // between subcarriers, Hz, either width
constexpr int kTones10 = 866;              // -433..432: the unused ones are counted too
// The adapter takes a running mean off its samples ahead of its converter: one pole, this long (seconds).
constexpr double kDcTau = 4.5e-6;
inline int tone10_of(int i) { return i - 433; }

// used tone i (0..431) is subcarrier -216..216 but 0
inline int tone_of(int i) { return i < 216 ? i - 216 : i - 215; }

// (Real and imaginary parts apart and each stage's turns in a row: plain C++ that compilers turn into vector
// instructions, on a PC and on a phone alike.)
template <int kN>
void fft_of(cf *x) {
  struct Tables {
    std::array<float, kN> wr, wi;  // the turns of the stage whose halves are `half` long, from index `half` on
    std::array<uint16_t, kN> to;   // each sample's place, bits reversed
  };
  static const Tables t = [] {
    Tables t{};
    for (int half = 1; half < kN; half *= 2)
      for (int j = 0; j < half; j++)
        t.wr[half + j] = float(std::cos(-kPi * j / half)), t.wi[half + j] = float(std::sin(-kPi * j / half));
    for (int i = 1, j = 0; i < kN; i++) {
      int bit = kN >> 1;
      for (; j & bit; bit >>= 1) j ^= bit;
      t.to[i] = uint16_t(j ^= bit);
    }
    return t;
  }();
  float re[kN], im[kN];
  for (int i = 0; i < kN; i++) re[t.to[i]] = x[i].real(), im[t.to[i]] = x[i].imag();
  for (int half = 1; half < kN; half *= 2) {
    const float *wr = &t.wr[half], *wi = &t.wi[half];
    for (int i = 0; i < kN; i += 2 * half) {
      float *__restrict ar = re + i, *__restrict ai = im + i, *__restrict br = re + i + half, *__restrict bi = im + i + half;
      for (int j = 0; j < half; j++) {
        const float vr = br[j] * wr[j] - bi[j] * wi[j], vi = br[j] * wi[j] + bi[j] * wr[j];
        br[j] = ar[j] - vr, bi[j] = ai[j] - vi;
        ar[j] += vr, ai[j] += vi;
      }
    }
  }
  for (int i = 0; i < kN; i++) x[i] = cf(re[i], im[i]);
}

// one output of the resampler: kN samples of each part against kN taps
template <int kN>
inline cf fir(const float *xr, const float *xi, const float *h) {
  float sr = 0, si = 0;
  for (int i = 0; i < kN; i++) sr += xr[i] * h[i], si += xi[i] * h[i];
  return {sr, si};
}

// the same-length part of the convolution of x with the window h (odd length)
template <typename T>
void smooth(const T *x, T *y, const float *h, int m, int count = kTones) {
  for (int i = 0; i < count; i++) {
    T sum{};
    for (int j = 0; j < m; j++) {
      const int at = i + (m - 1) / 2 - j;
      if (at >= 0 && at < count) sum += x[at] * h[j];
    }
    y[i] = sum;
  }
}

inline void fft(cf *x) { fft_of<kFft>(x); }

double bessel0(double x) {
  double sum = 1, term = 1;
  for (int k = 1; k < 40; k++) term *= (x / 2 / k) * (x / 2 / k), sum += term;
  return sum;
}

// Both antennas' tones to one set of symbols: each antenna's channel from the two header symbols (their squares drop
// the data), then the two weighted by it.
// sure: how strong each tone came out of it, for the code
void equalise(const std::vector<cf> (&S)[2], const float (&noise)[2], int hole, std::vector<cf> &Y, std::array<float, kTones> &sure) {
  // The channel estimate's smoothing over so many tones (KP_AR_HANN, KP_AR_BOX): wider than it was (11 and 15), which
  // MEASURED a few per cent more blocks at weak signal; the channel is taken as flat over a few MHz.
  static const int kHann = [] { const char *e = std::getenv("KP_AR_HANN"); return e ? std::atoi(e) : 21; }();
  static const int kBox = [] { const char *e = std::getenv("KP_AR_BOX"); return e ? std::atoi(e) : 31; }();
  static const auto hann = [] {
    std::vector<float> h(static_cast<size_t>(kHann), 0.0f);
    for (int i = 0; i < kHann; i++) h[size_t(i)] = float(0.5 - 0.5 * std::cos(2 * kPi * i / (kHann - 1)));
    return h;
  }();
  static const auto box = [] {
    std::vector<float> h(static_cast<size_t>(kBox), 1.0f / float(kBox));
    return h;
  }();
  cf H[2][kTones];
  for (int ant = 0; ant < 2; ant++) {
    const cf *X1 = &S[ant][kTones], *X2 = &S[ant][2 * kTones];
    cf q[kTones], qs[kTones];
    float p[kTones], ps[kTones];
    for (int i = 0; i < kTones; i++) q[i] = X1[i] * X1[i] + X2[i] * X2[i], p[i] = (std::norm(X1[i]) + std::norm(X2[i])) / 2;
    // The adapter leaves out what falls on its own centre (tone `hole`): noise there, and it must not steer the phase,
    // or every tone past it can come out turned over.
    constexpr int kHole = 4;  // tones each side (MEASURED: 1 is too few, 9 spoils the estimate itself)
    if (hole - kHole >= 4 && hole + kHole < kTones - 4) {
      const float beside = (p[hole - kHole - 1] + p[hole - kHole - 2] + p[hole + kHole + 1] + p[hole + kHole + 2]) / 4;
      for (int i = hole - kHole; i <= hole + kHole; i++) q[i] = 0, p[i] = beside;
    }
    smooth(q, qs, hann.data(), kHann);
    smooth(p, ps, box.data(), kBox);
    double phase = std::arg(qs[0]), unwrapped = phase;
    for (int i = 0; i < kTones; i++) {
      const double now = std::arg(qs[i]);
      double d = now - phase;
      while (d > kPi) d -= 2 * kPi;
      while (d < -kPi) d += 2 * kPi;
      unwrapped += d, phase = now;
      H[ant][i] = std::polar(std::sqrt(ps[i]), float(unwrapped / 2));
    }
  }
  double agree = 0;  // (each antenna's sign is its own: line B up with A on the header)
  for (int i = 0; i < kTones; i++) agree += std::real(std::conj(S[0][kTones + i] / H[0][i]) * (S[1][kTones + i] / H[1][i]));
  const float sign_b = agree < 0 ? -1.0f : 1.0f;
  Y.resize(size_t(kSymbols) * kTones);
  for (int i = 0; i < kTones; i++) {
    const float den = std::norm(H[0][i]) / noise[0] + std::norm(H[1][i]) / noise[1] + 1e-20f;
    sure[i] = den;
    const cf wa = std::conj(H[0][i]) / (noise[0] * den), wb = std::conj(H[1][i]) * (sign_b / (noise[1] * den));
    for (int s = 0; s < kSymbols; s++) Y[s * kTones + i] = S[0][s * kTones + i] * wa + S[1][s * kTones + i] * wb;
  }

}

// Symbol by symbol: the common turn (from the fourth powers, the quarter nearest the symbol before), then the tilt.
// use: n data tones of each video symbol, whose turned values go to z; all: every used tone, turned the same way.
void track(const cf *Y, const uint16_t *use, int n, cf *z, cf *all) {
  double prev = 0;
  for (int s = 0; s < kDataSymbols; s++, use += n, z += n, all += kTones) {
    const cf *y = &Y[(s + 3) * kTones];
    cf fourth(0, 0);
    for (int j = 0; j < n; j++) {
      const cf v2 = y[use[j]] * y[use[j]];
      fourth += v2 * v2;
    }
    double turn = std::arg(-fourth) / 4;
    turn += std::nearbyint((prev - turn) / (kPi / 2)) * (kPi / 2);
    const cf back = fast_turn(float(-turn));
    for (int j = 0; j < n; j++) z[j] = y[use[j]] * back;
    double slope = 0;
    for (int it = 0; it < 2; it++) {
      float a[kDataTones];
      double mean_a = 0, mean_x = 0;
      for (int j = 0; j < n; j++) {
        const cf r(z[j].real() >= 0 ? 1.0f : -1.0f, z[j].imag() >= 0 ? 1.0f : -1.0f);
        a[j] = fast_arg(z[j] * std::conj(r));
        mean_a += a[j], mean_x += tone_of(use[j]);
      }
      mean_a /= n, mean_x /= n;
      double num = 0, den = 0;
      for (int j = 0; j < n; j++) {
        const double x = tone_of(use[j]) - mean_x;
        num += (a[j] - mean_a) * x, den += x * x;
      }
      const double tilt = num / den, shift = mean_a - tilt * mean_x;
      for (int j = 0; j < n; j++) z[j] *= fast_turn(float(-(shift + tilt * tone_of(use[j]))));
      turn += shift, slope += tilt;
    }
    for (int i = 0; i < kTones; i++) all[i] = y[i] * fast_turn(float(-(turn + slope * tone_of(i))));
    prev = turn;
  }
}

// x[i] turned back by shift + tilt * tone10_of(i)
inline void untilt(cf *x, double shift, double tilt) {
  constexpr int kRun = 8;  // tones turned together
  cf turn = fast_turn(float(-(shift + tilt * tone10_of(0))));
  const cf step = fast_turn(float(-tilt));
  float sr[kRun], si[kRun];
  cf leap(1, 0);
  for (int k = 0; k < kRun; k++) sr[k] = leap.real(), si[k] = leap.imag(), leap *= step;
  float *p = reinterpret_cast<float *>(x);
  const auto run = [&](int n) {
    const float tr = turn.real(), ti = turn.imag();
    for (int k = 0; k < n; k++) {
      const float cr = tr * sr[k] - ti * si[k], ci = tr * si[k] + ti * sr[k], re = p[2 * k], im = p[2 * k + 1];
      p[2 * k] = re * cr - im * ci, p[2 * k + 1] = re * ci + im * cr;
    }
  };
  for (int i = 0; i < kTones10 / kRun; i++, turn *= leap, p += 2 * kRun) run(kRun);
  run(kTones10 % kRun);
}

}  // namespace

// A faster rate's two blocks from the equalised symbols. The pilots give each symbol's turn and tilt (and with them
// which way round it is); the data tones then settle both against the points they stand for.
void Phy::wide(const cf *Y, const Wide5 &w, const float *sure, Burst &out) const {
  static thread_local std::array<cf, kDataSymbols * kWideDataTones> z;
  // Each symbol's power before it is brought to one: a lost bank reaches here as a run of zeros, which that step would
  // make into a full-strength symbol of noise, and the code would take its bits for sure ones.
  static thread_local std::array<float, kDataSymbols> symbol_power;
  // What the pilots say of the channel, beyond the header's estimate: they are on every third carrier in turns.
  std::array<cf, (kTones + 1) / 3> piloted{};
  for (int s = 0; s < kDataSymbols; s++) {
    const cf *y = &Y[(s + 3) * kTones];
    cf q[kWidePilots];
    for (int j = 0; j < kWidePilots; j++) q[j] = y[w.pilots[s * kWidePilots + j]] * float(w.signs[s * kWidePilots + j]);
    int best = 0;
    cf line(0, 0);
    float most = -1;
    // (the score over the tilts is one hump, 0.0145 rad a tone wide against the 0.02 searched: every kCoarse-th tilt
    // finds it, then the ones between around the best; the same maximum as trying all 401, in a sixth of the work)
    const auto score = [&](int k) {
      const cf *turn = &_slopes[size_t(k) * kDataSymbols * kWidePilots + s * kWidePilots];
      cf sum(0, 0);
      for (int j = 0; j < kWidePilots; j++) sum += q[j] * turn[j];
      if (std::norm(sum) > most) most = std::norm(sum), best = k, line = sum;
    };
    constexpr int kCoarse = 20;
    for (int k = 0; k < kSlopes; k += kCoarse) score(k);
    const int centre = best;
    for (int k = std::max(0, centre - kCoarse + 1); k < std::min(kSlopes, centre + kCoarse); k++)
      if (k != centre) score(k);
    const float slope = float(kSlopeStep * (best - kSlopes / 2)), phase = fast_arg(line);
    cf *d = &z[s * kWideDataTones];
    float power = 1e-20f;
    for (int j = 0; j < kWideDataTones; j++) {
      const int t = w.tones[s * kWideDataTones + j];
      d[j] = y[t] * fast_turn(-(phase + slope * tone_of(t)));
      power += std::norm(d[j]);
    }
    symbol_power[s] = power / kWideDataTones;
    const float gain = 1 / std::sqrt(power / kWideDataTones);
    for (int j = 0; j < kWideDataTones; j++) d[j] *= gain;
    for (int j = 0; j < kWidePilots; j++) {
      const int t = w.pilots[s * kWidePilots + j];
      piloted[size_t(t + (t >= kTones / 2)) / 3] += q[j] * fast_turn(-(phase + slope * tone_of(t))) * gain;
    }
  }
  // the points along an axis: 1, 3, 5 and 7 times inner, as many as the rate has
  const bool four = w.bits >= 4, eight = w.bits == 6;
  const float inner = float(1 / std::sqrt(eight ? 42.0 : four ? 10.0 : 2.0)), border = four ? 2 * inner : 0;
  const auto level = [&](float x) {
    const float a = std::fabs(x);
    const float to = eight ? inner * (2 * std::min(std::floor(a / border), 3.0f) + 1) : four && a > border ? 3 * inner : inner;
    return x < 0 ? -to : to;
  };
  // The header's estimate is smooth over 31 tones, which points this close together do not forgive: each tone gets its
  // own correction, first from the pilots, then from the points themselves.
  static thread_local std::array<cf, kTones> fix;
  const auto apply_fix = [&] {
    for (int i = 0; i < kDataSymbols * kWideDataTones; i++) z[size_t(i)] *= fix[w.tones[size_t(i)]];
  };
  if (four) {
    constexpr int kHalf = 3, n = int(piloted.size());  // (pilots each side)
    float usual = 1e-20f;
    std::array<cf, (kTones + 1) / 3> smooth_one;
    for (int m = 0; m < n; m++) {
      cf sum(0, 0);
      float weight = 0;
      for (int k = std::max(0, m - kHalf); k <= std::min(n - 1, m + kHalf); k++) {
        const float a = float(kHalf + 1 - std::abs(k - m));
        sum += a * piloted[size_t(k)], weight += a;
      }
      smooth_one[size_t(m)] = sum / weight;
      usual += std::abs(smooth_one[size_t(m)]) / float(n);
    }
    for (int t = 0; t < kTones; t++) {
      const float at = std::clamp(float(t + (t >= kTones / 2) - 2) / 3, 0.0f, float(n - 1));
      const int m = std::min(int(at), n - 2);
      const cf h = (smooth_one[size_t(m)] * (float(m + 1) - at) + smooth_one[size_t(m + 1)] * (at - float(m))) / usual;
      fix[size_t(t)] = std::norm(h) > 0.05f ? 1.0f / h : cf(1, 0);
    }
    apply_fix();
  }
  const auto settle = [&](int s) {
    cf *d = &z[s * kWideDataTones];
    const uint16_t *tone = &w.tones[s * kWideDataTones];
    for (int it = 0; it < 2; it++) {
      double sw = 0, sx = 0, sa = 0, sxx = 0, sxa = 0;
      for (int j = 0; j < kWideDataTones; j++) {
        const cf r(level(d[j].real()), level(d[j].imag()));
        const double wt = std::norm(r), a = fast_arg(d[j] * std::conj(r)), x = tone_of(tone[j]);
        sw += wt, sx += wt * x, sa += wt * a, sxx += wt * x * x, sxa += wt * x * a;
      }
      const double tilt = (sw * sxa - sx * sa) / (sw * sxx - sx * sx), shift = (sa - tilt * sx) / sw;
      double along = 0, size = 0;
      for (int j = 0; j < kWideDataTones; j++) {
        d[j] *= fast_turn(float(-(shift + tilt * tone_of(tone[j]))));
        const cf r(level(d[j].real()), level(d[j].imag()));
        along += std::real(std::conj(r) * d[j]), size += std::norm(r);
      }
      const float back = float(size / along);
      for (int j = 0; j < kWideDataTones; j++) d[j] *= back;
    }
  };
  for (int s = 0; s < kDataSymbols; s++) settle(s);
  constexpr int kRounds = 2, kNear = 1;  // (tones each side; MEASURED: more rounds or wider is no better)
  for (int round = 0; four && round < kRounds; round++) {
    std::array<cf, kTones> along{};
    std::array<float, kTones> size{};
    for (int i = 0; i < kDataSymbols * kWideDataTones; i++) {
      if (symbol_power[size_t(i / kWideDataTones)] <= 0) continue;
      const cf v = z[size_t(i)], r(level(v.real()), level(v.imag()));
      along[w.tones[size_t(i)]] += v * std::conj(r), size[w.tones[size_t(i)]] += std::norm(r);
    }
    for (int t = 0; t < kTones; t++) {
      cf sum(0, 0);
      float weight = 1e-20f;
      for (int k = std::max(0, t - kNear); k <= std::min(kTones - 1, t + kNear); k++) sum += along[size_t(k)], weight += size[size_t(k)];
      const cf h = sum / weight;
      fix[size_t(t)] = std::norm(h) > 0.25f && std::norm(h) < 4 ? 1.0f / h : cf(1, 0);
    }
    apply_fix();
    for (int s = 0; s < kDataSymbols; s++) settle(s);
  }
  out.wide = &w;
  // in doubt: a value within a sixth of the way to the next point of the line between them
  const float margin = inner / 6;
  for (int h = 0; h < 2; h++) {
    int bad = 0;
    const auto doubtful = [&](float x) {
      const float a = std::fabs(x);
      return a < margin || (four && std::fabs(a - border) < margin) ||
             (eight && (std::fabs(a - 2 * border) < margin || std::fabs(a - 3 * border) < margin));
    };
    for (int i = h * kDataSymbols / 2 * kWideDataTones; i < (h + 1) * kDataSymbols / 2 * kWideDataTones; i++) {
      const float re = z[i].real(), im = z[i].imag();
      bad += doubtful(re) || doubtful(im);
    }
    out.bad[h] = bad;
    out.clean[h] = bad == 0;
    static thread_local std::array<int8_t, Wide5::kPlaces> soft;
    float mean = 1e-20f;
    for (int i = 0; i < kTones; i++) mean += sure[i] / kTones;
    // A symbol well below the burst's usual power (a bank lost in it, wholly or in part) is an erasure: no value at all.
    float usual;
    {
      std::array<float, kDataSymbols> sorted_power = symbol_power;
      std::nth_element(sorted_power.begin(), sorted_power.begin() + kDataSymbols / 2, sorted_power.end());
      usual = sorted_power[kDataSymbols / 2];
    }
    int8_t *q = soft.data();
    const auto value = [&](float x, float k) { *q++ = int8_t(std::clamp(x * k, -127.0f, 127.0f)); };
    for (int i = h * kDataSymbols / 2 * kWideDataTones; i < (h + 1) * kDataSymbols / 2 * kWideDataTones; i++) {
      const float re = z[i].real(), im = z[i].imag(),
                  k = symbol_power[i / kWideDataTones] < 0.6f * usual ? 0.0f : std::min(sure[w.tones[i]] / mean, 2.0f) * (32 / inner);
      // an axis: its sign, then whether the point is one of the inner half, then (of eight) whether of the middle ones
      for (const float x : {re, im}) {
        const float a = std::fabs(x);
        value(x, k);
        if (four) value((eight ? 2 : 1) * border - a, k);
        if (eight) value(border - std::fabs(a - 2 * border), k);
      }
    }
    out.coded = true;
    out.broken[h] = w.decode(h, soft.data(), out.packet[h], &out.fixed[h]);
  }
}

Phy::Phy(double centre_hz, int shift_tones, std::vector<const Wide5 *> wide, double rate)
    : _rate(rate), _up(rate == kRate ? 14 : 7), _ten(true), _wide(std::move(wide)), _mix_hz(kSignalHz - (centre_hz + shift_tones * kSpacing)) {
  resampler();
  band(rate == kRate ? 2 : 4);
  _unfilter.resize(kTones10);
  for (int i = 0; i < kTones10; i++) {
    const double w = 2 * kPi * (_mix_hz + tone10_of(i) * kSpacing) * kDcTau;
    const std::complex<double> jwt(0, std::fabs(w) < 0.05 ? 0.05 : w);
    // (and the transform's window starts half a prefix early)
    _unfilter[i] = cf((1.0 + jwt) / jwt * std::polar(1.0, 2 * kPi * tone10_of(i) * (kPrefix10 / 2) / kFft10));
  }
}

void Phy::resampler() {
  // a low pass at 1/25 of the rate the input and output share (140 or 280 MS/s), Kaiser window (beta 5), gain 7
  _taps.resize(2 * kHalf + 1);
  double total = 0;
  for (int i = -kHalf; i <= kHalf; i++) {
    const double s = i ? std::sin(kPi * i / kDown) / (kPi * i) : 1.0 / kDown, r = double(i) / kHalf;
    total += _taps[i + kHalf] = float(s * bessel0(5 * std::sqrt(1 - r * r)) / bessel0(5));
  }
  for (float &t : _taps) t = float(t * _up / total);
  // each place an output can fall among the inputs: its taps in the order of the samples they take, filled out with
  // zeros to a whole number of vectors
  _run = _up == 14 ? 40 : 72;
  _phases.assign(size_t(_up) * _run, 0.0f);
  for (int q = 0; q < _up; q++)
    for (int k = 0; 2 * kHalf - q - k * _up >= 0; k++) _phases[size_t(q) * _run + k] = _taps[2 * kHalf - q - k * _up];
}

Phy::Phy(const Layout &maps, double centre_hz, int shift_tones, std::vector<const Wide5 *> wide)
    : _maps(&maps), _wide(std::move(wide)), _mix_hz(kSignalHz - (centre_hz + shift_tones * kSpacing)) {
  resampler();
  band(4);
  // (every rate has the same pilots)
  if (_wide.empty()) return;
  const Wide5 *const w = _wide.front();
  _slopes.resize(size_t(kSlopes) * kDataSymbols * kWidePilots);
  for (int s = 0; s < kSlopes; s++)
    for (int i = 0; i < kDataSymbols * kWidePilots; i++)
      _slopes[size_t(s) * kDataSymbols * kWidePilots + i] =
          fast_turn(float(-kSlopeStep * (s - kSlopes / 2) * tone_of(w->pilots[i])));
}

// The detector's filter: group samples summed (their first null at rate / group: the signal's width).
void Phy::band(int group) {
  _group = group;
  for (int k = 0; k < group; k++) _band[k] = cf(std::polar(1.0, -2 * kPi * _mix_hz * k / _rate));
}

void Phy::feed(const cf *a, const cf *b, size_t n, const Sink &sink) {
  _a.insert(_a.end(), a, a + n);
  _b.insert(_b.end(), b, b + n);
  const uint64_t end = _base + _a.size();
  const double rate = this->rate();
  const int twice = int(rate / kRate), kStep = ar8030::kStep * twice;
  for (; (_next_step + 1) * kStep <= end; _next_step++) {
    const uint64_t at = _next_step * kStep;
    // the power in the signal's own band alone: sums of a few samples each, turned to the signal's frequency first. All
    // that the adapter hears besides is noise a weak burst would be lost in.
    float power = 0;
    const cf *const x = &_a[at - _base];
    for (int i = 0; i < kStep; i += _group) {
      cf sum(0, 0);
      for (int k = 0; k < _group; k++) sum += x[i + k] * _band[k];
      power += std::norm(sum) / float(_group);
    }
    const float db = 10 * std::log10(power / kStep + 1e-9f);
    // Exact silence is no level of the air: an adapter that sends replies hears nothing meanwhile, and as the
    // quietest it would put the threshold under the noise.
    if (power > 0) {
      if (_levels.size() < kLevels) _levels.push_back(db);
      else _levels[_level_at] = db, _level_at = (_level_at + 1) % kLevels;
    }
    if (((_next_step & 1023) == 1023 || (_next_step == 2047)) && !_levels.empty()) {
      std::vector<float> s = _levels;
      std::nth_element(s.begin(), s.begin() + s.size() * 3 / 100, s.end());
      const float low = s[s.size() * 3 / 100];
      std::nth_element(s.begin(), s.begin() + s.size() * 97 / 100, s.end());
      _threshold = (low + s[s.size() * 97 / 100]) / 2;
    }
    const bool on = db > _threshold;
    if (on && !_on && _seen_off) _on_at = at;
    if (!on) {
      if (_on && _on_at) {
        const double length = double(at - _on_at) / rate;
        if (length > 2.7e-3 && length < 2.9e-3) _pending.push_back({_on_at, at});
        else if (length > 0.5e-3 && !(length > 1.55e-3 && length < 1.75e-3)) _odd++;  // (1.675 ms: the uplink)
      }
      _on_at = 0;
      _seen_off = true;
    }
    _on = on;
  }
  // a burst is taken once the filter's and the search's samples after it are in
  size_t done = 0;
  for (; done < _pending.size() && _pending[done].second + 2000u * twice <= end; done++)
    take(_pending[done].first, _pending[done].second, sink);
  _pending.erase(_pending.begin(), _pending.begin() + done);
  deliver(sink, kAhead);
  // The air unit sends every cycle. A burst its power did not show (a louder signal nearby moves the threshold) is
  // looked for where it is due, for a quarter of a second after the last one that did show.
  const uint64_t cycle = uint64_t(kCycle * rate + 0.5), length = uint64_t(2.8e-3 * rate), near = 4000u * twice;
  while (_locked && _pending.empty() && _locked + cycle + length + 2 * near <= end) {
    const uint64_t due = _locked + cycle;
    if (_on && _on_at && _on_at < due + near && _on_at + near > due) break;  // it is showing now
    if (take(due, due + length, sink, true)) _flown++;
    static const int kMisses = [] {  // (how many cycles the flywheel goes on without sight of a burst; KP_AR_MISSES)
      const char *e = std::getenv("KP_AR_MISSES");
      return e ? std::atoi(e) : 600;
    }();
    _locked = ++_misses < kMisses ? due : 0;
  }
  // keep what a burst still to be taken, or still going on, reaches back to
  uint64_t keep = _next_step * kStep;
  if (!_pending.empty()) keep = std::min(keep, _pending.front().first);
  if (_locked) keep = std::min(keep, _locked + cycle);
  if (_on && _on_at) keep = std::min(keep, _on_at);
  keep = keep > near ? keep - near : 0;
  if (keep > _base + 200000u * twice) {
    const size_t drop = size_t(keep - _base);
    _a.erase(_a.begin(), _a.begin() + drop);
    _b.erase(_b.begin(), _b.begin() + drop);
    _base = keep;
  }
}

bool Phy::take(uint64_t from, uint64_t to, const Sink &sink, bool due) {
  // the output grid of the resampler lines up with the input every 25 samples
  const int twice = int(_rate / kRate);
  const uint64_t origin = (from - std::min<uint64_t>(from, 500u * twice)) / kDown * kDown;
  if (origin < _base) return false;
  const size_t in = size_t(std::min<uint64_t>(to + 2000u * twice, _base + _a.size()) - origin);
  const size_t out = in * _up / kDown;
  // mixed down to the signal's centre, then filtered. The mixer's phase at the start makes no difference (it is part of
  // the channel found from the header), so its turns are worked out once and used for every burst.
  while (_osc[0].size() < in) {
    const double at = -2 * kPi * _mix_hz / rate() * double(_osc[0].size());
    _osc[0].push_back(float(std::cos(at))), _osc[1].push_back(float(std::sin(at)));
  }
  std::vector<cf> ya(out), yb(out);
  const auto filter = [&](const std::vector<cf> &raw, std::vector<cf> &y) {
    const cf *x = &raw[origin - _base];
    std::vector<float> re(in + _run), im(in + _run);  // (zeros after, for the last outputs' taps)
    const float *c = _osc[0].data(), *q = _osc[1].data();
    for (size_t i = 0; i < in; i++) {
      const float a = x[i].real(), b = x[i].imag();
      re[i] = a * c[i] - b * q[i], im[i] = a * q[i] + b * c[i];
    }
    for (size_t m = 0; m < out; m++) {
      const int64_t centre = int64_t(m) * kDown;
      int64_t first = centre - kHalf;
      first = first <= 0 ? 0 : (first + _up - 1) / _up;
      const int top = int(centre - first * _up + kHalf);  // the tap the first of those samples takes
      if (centre >= kHalf) {
        const float *taps = &_phases[size_t(2 * kHalf - top) * _run];
        y[m] = _up == 14 ? fir<40>(re.data() + first, im.data() + first, taps) : fir<72>(re.data() + first, im.data() + first, taps);
      } else {  // (the first few reach back before the samples)
        float sr = 0, si = 0;
        for (int i = top, n = 0; i >= 0 && n < int(in); i -= _up, n++) sr += re[n] * _taps[i], si += im[n] * _taps[i];
        y[m] = {sr, si};
      }
    }
  };
  if (_ten) {  // (twice the output: an antenna on each of two cores)
    auto other = std::async(std::launch::async, [&] { filter(_b, yb); });
    filter(_a, ya);
    other.get();
  } else {
    filter(_a, ya), filter(_b, yb);
  }
  Burst b;
  b.time = double(from) / rate();
  const int start = int((from - origin) * _up / kDown);
  double power_a = 0, power_b = 0;
  const size_t first = size_t(from - _base), last = std::min(size_t(to - _base), _a.size());
  for (size_t i = first; i < last; i++) power_a += std::norm(_a[i]), power_b += std::norm(_b[i]);
  if (last > first) b.level = float(std::sqrt(std::max(power_a, power_b) / double(last - first)));
  for (size_t i = first; i < last; i++) b.zeros += _a[i] == cf(0, 0) && _b[i] == cf(0, 0);
  // (demodulating one takes half a cycle or more, at either width: on other cores, a few in flight, handed on in order.
  // MEASURED at 5 MHz on the S25 Ultra: 7-10 ms of a 5.6 ms cycle on one thread, and the queue behind it filled and
  // dropped bursts when the core ran slow or was shared.)
  if (!due) {
    _locked = from, _misses = 0;
    _ahead.push_back(std::async(std::launch::async, [this, b, start, ya = std::move(ya), yb = std::move(yb)]() mutable {
      const bool found = _ten ? read10(ya, yb, start, b) : read(ya, yb, start, b);
      return std::make_pair(found, b);
    }));
    deliver(sink, kAhead);
    return true;
  }
  deliver(sink, 0);  // (those before it first)
  if (!(_ten ? read10(ya, yb, start, b) : read(ya, yb, start, b))) return false;
  // (a flown burst with more doubtful tones than this in both blocks has nothing in it. The code puts right far more than
  // 40 of them: MEASURED, a weak signal's flown bursts were thrown away that it read whole; at 400 pure noise still is.)
  static const int kBad = [] {
    const char *e = std::getenv("KP_AR_BAD");
    return e ? std::atoi(e) : 400;
  }();
  if (due && b.bad[0] > kBad && b.bad[1] > kBad) return false;  // nothing there
  if (!due) _locked = from, _misses = 0;
  _bursts++;
  sink(b);
  return true;
}

void Phy::deliver(const Sink &sink, size_t keep) {
  while (!_ahead.empty() &&
         (_ahead.size() > keep || _ahead.front().wait_for(std::chrono::seconds(0)) == std::future_status::ready)) {
    const auto [found, b] = _ahead.front().get();
    _ahead.pop_front();
    if (found) _bursts++, sink(b);
  }
}

// A carrier taken a whole subcarrier wrong reads nothing, and so nothing corrects it: what a start with the two ends more
// than half a subcarrier apart does. The header shows it (Burst::turning), and the burst is read again with that taken
// out. Only bursts that did not read are tried again: one that reads is left as it was.
bool Phy::read(const std::vector<cf> &ya, const std::vector<cf> &yb, int start, Burst &out) const {
  const auto nothing = [](const Burst &b) { return b.unread || (b.bad[0] > 40 && b.bad[1] > 40); };
  const Burst fresh = out;
  if (!demodulate(ya, yb, start, out, 0)) return false;
  if (out.turning && nothing(out)) {
    Burst again = fresh;
    if (demodulate(ya, yb, start, again, out.turning) && !nothing(again)) out = again;
  }
  return true;
}

bool Phy::demodulate(const std::vector<cf> &ya, const std::vector<cf> &yb, int start, Burst &out, int turn_by) const {
  // where the symbols begin and the oscillators' difference: from each symbol's prefix against its tail
  const int first = start + kPreamble - kSearch;
  if (first < 0 || size_t(first + 2 * kSearch + kSymbols * kSymbol) > ya.size()) return false;
  int off = 0;
  cf corr(0, 0);
  float best = -1;
  for (int o = first; o < first + 2 * kSearch; o++) {
    float re = 0, im = 0;
    for (const auto *y : {&ya, &yb})
      for (int s = 1; s < kSymbols; s++) {
        const cf *head = y->data() + o + s * kSymbol, *tail = head + kFft;
        for (int i = 0; i < kPrefix; i++) {
          re += tail[i].real() * head[i].real() + tail[i].imag() * head[i].imag();
          im += tail[i].real() * head[i].imag() - tail[i].imag() * head[i].real();
        }
      }
    const float m = re * re + im * im;
    if (m > best) best = m, off = o, corr = cf(re, im);
  }
  // The prefix gives the offset only to the nearest subcarrier: past a half either way it reads as one to the other
  // side, and nothing decodes. The oscillators drift there as they warm. So it is followed: taken as the value nearest
  // the last bursts that were read.
  double eps = -std::arg(corr) / (2 * kPi);
  eps += std::round(_carrier.load(std::memory_order_relaxed) - eps) + turn_by;
  const auto follow = [&] {
    if (!out.unread && (out.bad[0] <= 40 || out.bad[1] <= 40)) {
      const double c = _carrier.load(std::memory_order_relaxed);
      _carrier.store(float(c + 0.2 * (eps - c)), std::memory_order_relaxed);
    }
  };

  // both antennas' used tones
  static thread_local std::vector<cf> S[2];
  float noise[2];
  const auto spectra = [&](int ant) {
    const std::vector<cf> &y = ant ? yb : ya;
    S[ant].resize(size_t(kSymbols) * kTones);
    double quiet = 0;
    int quiet_n = 0;
    for (int s = 0; s < kSymbols; s++) {
      cf x[kFft];
      const int at = s * kSymbol + kPrefix / 2;
      const double step = -2 * kPi * eps / kFft;
      cf osc(float(std::cos(step * at)), float(std::sin(step * at)));
      const cf turn(float(std::cos(step)), float(std::sin(step)));
      for (int i = 0; i < kFft; i++) x[i] = y[off + at + i] * osc, osc *= turn;
      fft(x);
      // (each tone's turn for the half prefix is the same in every symbol: made once)
      static const std::array<cf, kTones> prefix_turn = [] {
        std::array<cf, kTones> r;
        for (int i = 0; i < kTones; i++) {
          const double a = 2 * kPi * tone_of(i) * (kPrefix / 2) / kFft;
          r[i] = cf(float(std::cos(a)), float(std::sin(a)));
        }
        return r;
      }();
      for (int i = 0; i < kTones; i++) S[ant][s * kTones + i] = x[(tone_of(i) + kFft) % kFft] * prefix_turn[i];
      if (s)
        for (int t = 221; t < 250; t++) quiet += std::norm(x[t]) + std::norm(x[kFft - t]), quiet_n += 2;
    }
    noise[ant] = float(quiet / quiet_n) + 1e-12f;
  };
  spectra(0), spectra(1);
  // The second and third header symbols differ by signs alone, so their product, squared, shows how far the carrier still
  // turns from one to the other: nothing when eps is right, 45 degrees for each whole subcarrier it was taken wrong.
  {
    cf turned(0, 0);
    float all_of_it = 0;
    for (int ant = 0; ant < 2; ant++)
      for (int i = 0; i < kTones; i++) {
        const cf d = S[ant][2 * kTones + i] * std::conj(S[ant][kTones + i]);
        turned += d * d, all_of_it += std::norm(d);
      }
    const int out_by = int(std::lround(std::arg(turned) / float(kPi / 4)));
    if (std::abs(turned) > 0.5f * all_of_it && out_by && std::abs(out_by) <= 2) {
      out.turning = out_by;
    }
  }

  static thread_local std::vector<cf> Y, Y0;
  static thread_local std::array<float, kTones> sure, other;
  // (the adapter's centre, as a tone's index)
  const int hole = int(std::lround(-_mix_hz / kSpacing)) + kTones / 2;
  equalise(S, noise, hole, Y, sure);
  {  // (the header's channel over each aerial's noise, summed over the tones: the combined signal-to-noise ratio)
    double total = 0;
    for (int i = 0; i < kTones; i++) total += sure[i];
    out.snr_db = float(10 * std::log10(total / kTones + 1e-9));
  }

  // MCS 0's layout was learned with the signal taken one tone higher than the faster rates': its tone t is theirs
  // t + 1, and each symbol turns 1/16 further than the one before. Its part gets the tones that way. (Retuning could not
  // serve both: the rate changes from one burst to the next.)
  static thread_local std::vector<cf> T[2];
  const auto theirs = [](int i) {  // where MCS 0's tone i is among the others'; -1: nowhere
    const int t = tone_of(i) + 1;
    return !t || t > kTones / 2 ? -1 : t < 0 ? t + kTones / 2 : t + kTones / 2 - 1;
  };
  for (int ant = 0; ant < 2; ant++) {
    T[ant].assign(size_t(kSymbols) * kTones, cf(0, 0));
    for (int s = 0; s < kSymbols; s++) {
      const cf turn = fast_turn(float(-2 * kPi * s * kSymbol / kFft));
      for (int i = 0; i < kTones; i++)
        if (theirs(i) >= 0) T[ant][s * kTones + i] = S[ant][s * kTones + theirs(i)] * turn;
    }
  }
  equalise(T, noise, hole + 1, Y0, other);

  // the burst's own sign, against symbol 0 as the maps know it
  static thread_local std::array<float, kTones> level;
  for (int i = 0; i < kTones; i++) level[i] = std::abs(_maps->reference[i]);
  std::array<float, kTones> sorted = level;
  std::sort(sorted.begin(), sorted.end());
  const float median = (sorted[kTones / 2 - 1] + sorted[kTones / 2]) / 2;
  double match = 0;
  for (int i = 0; i < kTones; i++)
    if (level[i] > median) match += std::real(std::conj(_maps->reference[i]) * Y0[i]);
  if (match < 0)
    for (cf &v : Y0) v = -v;
  double match_wide = 0;  // (the same for the faster rates' header)
  for (int i = 0; i < kTones; i++)
    if (level[i] > median && theirs(i) >= 0) match_wide += std::real(std::conj(_maps->reference[i]) * Y[theirs(i)]);
  if (match_wide < 0)
    for (cf &v : Y) v = -v;

  static thread_local std::array<cf, kDataSymbols * kDataTones> Z;
  static thread_local std::array<cf, kDataSymbols * kTones> all;  // every used tone, turned the same way
  track(Y0.data(), _maps->tones.data(), kDataTones, Z.data(), all.data());

  // a tone's two copies differ by the pattern, and the burst may be a quarter turn round from the header
  int differ = 0;
  for (int i = 0; i < kDataSymbols * kDataTones; i++)
    differ += (Z[i].real() > 0) ^ (Z[i].imag() > 0) ^ _maps->pattern[i];
  const bool turned = differ > kDataSymbols * kDataTones / 2;
  // At MCS 2 nearly every tone fits the pattern (or its opposite). I and Q that go their own ways are MCS 3.
  const int astray = std::min(differ, kDataSymbols * kDataTones - differ);
  if (!_wide.empty() && astray > kDataSymbols * kDataTones / 4) {
    // which rate: the one whose header bits this burst's header symbols are
    const Wide5 *rate = nullptr;
    float best = 0;
    for (const Wide5 *w : _wide) {
      const int which = w->mcs == 3 ? 0 : w->mcs == 5 ? 1 : w->mcs == 6 ? 2 : -1;
      if (which < 0) continue;
      float score = 0;
      int wrong = 0;
      for (const RateMark &m : kRateMarks) {
        const float v = Y[kTones + m.at].real() * (m.bit[which] ? 1.0f : -1.0f);
        score += v, wrong += v < 0;
      }
      if (wrong <= 1 && (!rate || score > best)) rate = w, best = score;
    }
    const auto lost = [&] { return !out.wide || (out.broken[0] == out.wide->words && out.broken[1] == out.wide->words); };
    if (rate) wide(Y.data(), *rate, sure.data(), out);
    // Header marks are known for MCS 3, 5 and 6 alone. The others show by their code: each is tried, the one that fitted
    // last first, and noise fits none.
    if (lost()) {
      const Burst was = out;
      const Wide5 *const before = _unnamed.load(std::memory_order_relaxed);
      const auto attempt = [&](const Wide5 *w) {
        wide(Y.data(), *w, sure.data(), out);
        const bool fits = out.packet[0].ok || out.packet[1].ok;
        if (fits) _unnamed.store(w, std::memory_order_relaxed);
        return fits;
      };
      bool found = before && attempt(before);
      for (const Wide5 *w : _wide)
        if (!found && w != before && w->mcs > 6) found = attempt(w);
      if (!found) out = was;
    }
    if (!out.wide) {
      out.unread = true;
      out.bad[0] = out.bad[1] = kDataSymbols / 2 * kWideDataTones;
    }
    follow();
    return true;
  }
  constexpr int kData = kDataSymbols * kDataTones / 2;
  for (int h = 0; h < 2; h++) {
    int bad = 0;
    for (int i = 0; i < kData; i++) {
      const int at = h * kData + i;
      const bool re = Z[at].real() > 0, im = Z[at].imag() > 0;
      bad += ((re ^ im ^ _maps->pattern[at]) != turned) || std::fabs(Z[at].real()) < 0.2f || std::fabs(Z[at].imag()) < 0.2f;
    }
    out.bad[h] = bad;
    out.clean[h] = bad == 0;
    out.bits[h].fill(0);
    for (int i = 0; i < kBlockBits; i++) {
      const cf v = all[h * kBlockBits + i];
      if (turned ? !(v.imag() > 0) : v.real() > 0) out.bits[h][i >> 3] |= uint8_t(0x80 >> (i & 7));
    }
  }
  follow();
  return true;
}

// A 10 MHz link's pilots: in data symbol s every ninth tone is reserved (which ninth moves every two symbols), 96 in
// all, and every other one of those is a pilot of known sign. (The rule is the one mh1412/Artosyn-Reverse-Engineering
// describes for 20 MHz; at 10 MHz its sign sequence starts 96 places on. Checked on our recording w10c: the 48 pilots
// of a symbol agree to 1.000.)
struct Pilots10 {
  static constexpr int kEach = 48;
  uint16_t at[kDataSymbols][kEach];  // the tone's index
  float sign[kDataSymbols][kEach];
  Pilots10() {
    uint8_t seq[2047] = {0, 1, 0, 1, 1, 0, 1, 1, 1, 1, 0};
    for (int n = 11; n < 2047; n++) seq[n] = seq[n - 2] ^ seq[n - 3] ^ seq[n - 10] ^ seq[n - 11];
    for (int s = 0; s < kDataSymbols; s++) {
      const int j = s + 2, p = j / 2;  // (the two header symbols are 0 and 1)
      int phi, parity;
      if (j % 2 == 0) phi = 1903 + 1364 * p / 3, parity = p % 3 != 2;
      else phi = 1903 + 1364 * (p - 1) / 3 - (p % 3 == 1), parity = p % 3 == 2;
      int m = 0, n = 0;
      for (int t = -432; t <= 432; t++) {
        if (!t || (t % 9 + 9) % 9 != (8 + 3 * p) % 9) continue;
        if ((t % 2 + 2) % 2 == parity && n < kEach) at[s][n] = uint16_t(t + 433), sign[s][n] = seq[(phi + 96 + m) % 2047] ? 1.0f : -1.0f, n++;
        m++;
      }
      for (; n < kEach; n++) at[s][n] = 433, sign[s][n] = 0;
    }
  }
};

// (as read(): a carrier taken a whole subcarrier wrong reads nothing, the header shows it, and the burst is read again)
bool Phy::read10(const std::vector<cf> &ya, const std::vector<cf> &yb, int start, Burst &out) const {
  const auto nothing = [](const Burst &b) { return !b.packet[0].ok && !b.packet[1].ok; };
  const Burst fresh = out;
  if (!demodulate10(ya, yb, start, out, 0)) return false;
  if (out.turning && nothing(out)) {
    Burst again = fresh;
    if (demodulate10(ya, yb, start, again, out.turning) && !nothing(again)) out = again;
  }
  return true;
}

bool Phy::demodulate10(const std::vector<cf> &ya, const std::vector<cf> &yb, int start, Burst &out, int turn_by) const {
  const int first = start + kPreamble10 - kSearch10;
  if (first < 0 || size_t(first + 2 * kSearch10 + kSymbols * kSymbol10) > ya.size()) return false;
  std::array<cf, 2 * kSearch10> sums{};
  for (const auto *y : {&ya, &yb})
    for (int s = 1; s < kSymbols; s++) {
      const cf *head = y->data() + first + s * kSymbol10, *tail = head + kFft10;
      std::array<cf, 2 * kSearch10 + kPrefix10> c;
      for (int i = 0; i < 2 * kSearch10 + kPrefix10; i++)
        c[i] = cf(tail[i].real() * head[i].real() + tail[i].imag() * head[i].imag(),
                  tail[i].real() * head[i].imag() - tail[i].imag() * head[i].real());
      cf sum(0, 0);
      for (int i = 0; i < kPrefix10; i++) sum += c[i];
      for (int o = 0; o < 2 * kSearch10; o++) sums[o] += sum, sum += c[o + kPrefix10] - c[o];
    }
  int off = first;
  cf corr(0, 0);
  float best = -1;
  for (int o = 0; o < 2 * kSearch10; o++)
    if (std::norm(sums[o]) > best) best = std::norm(sums[o]), off = first + o, corr = sums[o];
  // (followed past half a subcarrier, as in demodulate)
  const float carrier = _carrier10.load(std::memory_order_relaxed);
  double eps = -std::arg(corr) / (2 * kPi);
  eps += std::round(carrier - eps) + turn_by;

  static thread_local std::vector<cf> S[2], Y, Z;
  float noise[2];
  for (int ant = 0; ant < 2; ant++) {
    const std::vector<cf> &y = ant ? yb : ya;
    S[ant].resize(size_t(kSymbols) * kTones10);
    double quiet = 0;
    for (int s = 0; s < kSymbols; s++) {
      cf x[kFft10];
      const int at = s * kSymbol10 + kPrefix10 / 2;
      const double step = -2 * kPi * eps / kFft10;
      cf osc(float(std::cos(step * at)), float(std::sin(step * at)));
      const cf turn(float(std::cos(step)), float(std::sin(step)));
      for (int i = 0; i < kFft10; i++) x[i] = y[off + at + i] * osc, osc *= turn;
      fft_of<kFft10>(x);
      for (int i = 0; i < kTones10; i++) S[ant][s * kTones10 + i] = x[(tone10_of(i) + kFft10) % kFft10] * _unfilter[i];
      if (s)
        for (int i = 460; i < 560; i++) quiet += std::norm(x[i]);
    }
    noise[ant] = float(quiet / ((kSymbols - 1) * 100)) + 1e-12f;
  }

  // The second and third header symbols differ by signs alone: how far the carrier still turns from one to the other,
  // squared, is nothing when eps is right and 45 degrees for each whole subcarrier it was taken wrong.
  {
    cf turned(0, 0);
    float all_of_it = 0;
    for (int ant = 0; ant < 2; ant++)
      for (int i = 0; i < kTones10; i++) {
        const cf d = S[ant][2 * kTones10 + i] * std::conj(S[ant][kTones10 + i]);
        turned += d * d, all_of_it += std::norm(d);
      }
    const int out_by = int(std::lround(std::arg(turned) / float(kPi / 4)));
    if (std::abs(turned) > 0.5f * all_of_it && out_by && std::abs(out_by) <= 2) out.turning = out_by;
  }

  // each antenna's channel from the two header symbols (their squares drop the data)
  // The channel estimate's smoothing over so many tones (KP_AR_HANN, KP_AR_BOX): wider than it was (11 and 15), which
  // MEASURED a few per cent more blocks at weak signal; the channel is taken as flat over a few MHz.
  static const int kHann = [] { const char *e = std::getenv("KP_AR_HANN"); return e ? std::atoi(e) : 21; }();
  static const int kBox = [] { const char *e = std::getenv("KP_AR_BOX"); return e ? std::atoi(e) : 31; }();
  static const auto hann = [] {
    std::vector<float> h(static_cast<size_t>(kHann), 0.0f);
    for (int i = 0; i < kHann; i++) h[size_t(i)] = float(0.5 - 0.5 * std::cos(2 * kPi * i / (kHann - 1)));
    return h;
  }();
  static const auto box = [] {
    std::vector<float> h(static_cast<size_t>(kBox), 1.0f / float(kBox));
    return h;
  }();
  const double dc = -_mix_hz / kSpacing;  // the adapter's DC point, in subcarriers
  static thread_local std::array<cf, kTones10> H[2];
  for (int ant = 0; ant < 2; ant++) {
    const cf *X1 = &S[ant][kTones10], *X2 = &S[ant][2 * kTones10];
    std::array<cf, kTones10> q, qs;
    std::array<float, kTones10> p, ps;
    for (int i = 0; i < kTones10; i++)
      q[i] = X1[i] * X1[i] + X2[i] * X2[i], p[i] = (std::norm(X1[i]) + std::norm(X2[i])) / 2;
    // (where the DC point is inside the signal, the tones beside it are too noisy to take the channel from)
    for (int i = 0; i < kTones10; i++)
      if (std::fabs(tone10_of(i) - dc) < 1.5) {
        int lo = i - 1, hi = i + 1;
        while (lo > 0 && std::fabs(tone10_of(lo) - dc) < 1.5) lo--;
        while (hi < kTones10 - 1 && std::fabs(tone10_of(hi) - dc) < 1.5) hi++;
        if (lo < 0 || hi >= kTones10) continue;
        const float f = float(i - lo) / float(hi - lo);
        q[i] = q[lo] * (1 - f) + q[hi] * f, p[i] = p[lo] * (1 - f) + p[hi] * f;
      }
    smooth(q.data(), qs.data(), hann.data(), kHann, kTones10);
    smooth(p.data(), ps.data(), box.data(), kBox, kTones10);
    double phase = std::arg(qs[0]), unwrapped = phase;
    for (int i = 0; i < kTones10; i++) {
      const double now = std::arg(qs[i]);
      double d = now - phase;
      while (d > kPi) d -= 2 * kPi;
      while (d < -kPi) d += 2 * kPi;
      unwrapped += d, phase = now;
      H[ant][i] = std::polar(std::sqrt(ps[i]), float(unwrapped / 2));
    }
  }
  double agree = 0;
  for (int i = 0; i < kTones10; i++)
    agree += std::real(std::conj(S[0][kTones10 + i] / H[0][i]) * (S[1][kTones10 + i] / H[1][i]));
  const float sign_b = agree < 0 ? -1.0f : 1.0f;
  Y.resize(size_t(kSymbols) * kTones10);
  for (int i = 0; i < kTones10; i++) {
    const float den = std::norm(H[0][i]) / noise[0] + std::norm(H[1][i]) / noise[1] + 1e-20f;
    const cf wa = std::conj(H[0][i]) / (noise[0] * den), wb = std::conj(H[1][i]) * (sign_b / (noise[1] * den));
    for (int s = 0; s < kSymbols; s++) Y[s * kTones10 + i] = S[0][s * kTones10 + i] * wa + S[1][s * kTones10 + i] * wb;
  }
  // symbol by symbol: its turn, and the tilt (which adds up over a burst), settled against the 16-QAM points
  const float inner = float(1 / std::sqrt(10.0));
  const auto level = [&](float x) {
    const float a = std::fabs(x) > 2 * inner ? 3 * inner : inner;
    return x < 0 ? -a : a;
  };
  Z.resize(size_t(kDataSymbols) * kTones10);
  double prev = 0, slope = 0;
  for (int s = 0; s < kDataSymbols; s++) {
    const cf *y = &Y[(s + 3) * kTones10];
    cf *d = &Z[s * kTones10];
    std::array<float, kTones10> size;
    for (int i = 0; i < kTones10; i++) size[i] = std::norm(y[i]);
    std::nth_element(size.begin(), size.begin() + kTones10 / 2, size.end());
    const float unit = 1 / std::sqrt(size[kTones10 / 2] * 1.1f + 1e-20f);
    for (int i = 0; i < kTones10; i++) d[i] = y[i] * unit;
    untilt(d, 0, slope);
    // the symbol's turn, and what is left of its tilt, from its pilots
    static const Pilots10 pilots;
    cf v[Pilots10::kEach], sum(0, 0);
    float size_sum = 0;
    for (int j = 0; j < Pilots10::kEach; j++) {
      const int i = pilots.at[s][j];
      v[j] = std::fabs(tone10_of(i) - dc) < 1.5 ? cf(0, 0) : d[i] * pilots.sign[s][j];
      sum += v[j], size_sum += std::abs(v[j]);
    }
    double turn, tilt0 = 0;
    if (std::abs(sum) > 0.5f * size_sum) {
      const float at = std::arg(sum);
      const cf back0 = fast_turn(-at);
      double sw = 0, sx = 0, sa = 0, sxx = 0, sxa = 0;
      for (int j = 0; j < Pilots10::kEach; j++) {
        const cf r = v[j] * back0;
        if (!(r.real() > 0)) continue;
        const double w = std::norm(r), x = tone10_of(pilots.at[s][j]), a = r.imag() / r.real();
        sw += w, sx += w * x, sa += w * a, sxx += w * x * x, sxa += w * x * a;
      }
      const double den = sw * sxx - sx * sx + 1e-20;
      tilt0 = (sw * sxa - sx * sa) / den;
      turn = at + (sa - tilt0 * sx) / (sw + 1e-20);
      // (the channel is known to half a turn only: the first symbol's pilots settle which, the rest stay with it)
      if (s) turn += std::nearbyint((prev - turn) / kPi) * kPi;
    } else {  // pilots lost in the noise: from the data, as far as a quarter turn can be told
      cf fourth(0, 0);
      for (int i = 0; i < kTones10; i++) {
        const cf v2 = d[i] * d[i];
        fourth += v2 * v2;
      }
      turn = std::arg(-fourth) / 4;
      turn += std::nearbyint((prev - turn) / (kPi / 2)) * (kPi / 2);
    }
    untilt(d, turn, tilt0);
    slope += tilt0;
    float power = 0;
    for (int i = 0; i < kTones10; i++) power += std::min(std::norm(d[i]), 4.0f);
    const float gain = 1 / std::sqrt(power / kTones10 + 1e-20f);
    for (int i = 0; i < kTones10; i++) d[i] *= gain;
    for (int it = 0; it < 3; it++) {
      // a line through the tones' angles from their points (the angle taken as its tangent), the larger points weighing
      // more; and the points' size
      float sw = 0, sx = 0, sa = 0, sxx = 0, sxa = 0, along = 0, points = 0;
      for (int i = 0; i < kTones10; i++) {
        const float re = d[i].real(), im = d[i].imag();
        const float rr = level(re), ri = level(im), p = rr * rr + ri * ri;
        const float dot = re * rr + im * ri, cross = im * rr - re * ri;
        const float within = re * re + im * im < 4 && dot > 0 ? 1.0f : 0.0f;
        const float a = cross / (dot > 0 ? dot : 1.0f), w = within * p * p, x = float(tone10_of(i));
        sw += w, sx += w * x, sa += w * a, sxx += w * x * x, sxa += w * x * a;
        along += within * p * dot, points += within * p * p;
      }
      const double den = double(sw) * sxx - double(sx) * sx + 1e-20;
      const double tilt = (double(sw) * sxa - double(sx) * sa) / den, shift = (sa - tilt * sx) / (sw + 1e-20);
      untilt(d, shift, tilt);
      const float scale = points / (along + 1e-20f);
      for (int i = 0; i < kTones10; i++) d[i] *= scale;
      turn += shift, slope += tilt;
    }
    prev = turn;
  }
  // what the channel estimate left of each tone's own gain, from the whole burst
  for (int it = 0; it < 2; it++) {
    float along[kTones10] = {}, across[kTones10] = {}, points[kTones10] = {};
    for (int s = 0; s < kDataSymbols; s++) {
      const cf *z = &Z[s * kTones10];
      for (int i = 0; i < kTones10; i++) {
        const float re = z[i].real(), im = z[i].imag(), rr = level(re), ri = level(im);
        along[i] += re * rr + im * ri, across[i] += im * rr - re * ri, points[i] += rr * rr + ri * ri;
      }
    }
    cf back[kTones10];
    for (int i = 0; i < kTones10; i++) {
      const cf g(along[i] / points[i], across[i] / points[i]);
      back[i] = std::abs(g - cf(1, 0)) < 0.6f ? 1.0f / g : cf(1, 0);
    }
    for (int s = 0; s < kDataSymbols; s++)
      for (int i = 0; i < kTones10; i++) Z[s * kTones10 + i] *= back[i];
  }

  // the data tones of each symbol, lowest first: every ninth carrier (which, moves every two symbols) is a pilot or empty
  constexpr int kData10 = 768, kBlockTones = kDataSymbols / 2 * kData10;
  static const auto data_tones = [] {
    std::vector<uint32_t> t;
    for (int s = 0; s < kDataSymbols; s++)
      for (int k = -432; k <= 432; k++)
        if (k && (k % 9 + 9) % 9 != (2 + 3 * (s / 2 % 3)) % 9) t.push_back(uint32_t(s * kTones10 + k + 433));
    return t;
  }();
  const float border = 2 * inner, margin = inner / 6;
  const auto doubtful = [&](float x) { return std::fabs(x) < margin || std::fabs(std::fabs(x) - border) < margin; };
  // how sure each tone is, for the code: its strength on the aerials against the burst's mean
  static thread_local std::vector<float> sure;
  sure.resize(kTones10);
  float mean = 0;
  for (int i = 0; i < kTones10; i++)
    sure[i] = std::norm(H[0][i]) / noise[0] + std::norm(H[1][i]) / noise[1], mean += sure[i];
  for (float &v : sure) v = std::min(v / (mean / kTones10 + 1e-20f), 2.0f) * (32 / inner);
  static thread_local std::vector<int8_t> soft;
  soft.resize(size_t(2) * kBlockTones * 4);
  int8_t *q = soft.data();
  for (int h = 0; h < 2; h++) {
    int bad = 0;
    for (int i = h * kBlockTones; i < (h + 1) * kBlockTones; i++) {
      const cf v = Z[data_tones[size_t(i)]];
      bad += doubtful(v.real()) || doubtful(v.imag());
      const float k = sure[data_tones[size_t(i)] % kTones10];
      const float at[4] = {v.real(), border - std::fabs(v.real()), v.imag(), border - std::fabs(v.imag())};
      for (int b = 0; b < 4; b++) *q++ = int8_t(std::clamp(at[b] * k, -127.0f, 127.0f));
    }
    out.bad[h] = bad;
    out.clean[h] = bad == 0;
  }
  // The rate: nothing here reads the header's word for it, so the one read last is tried first, and the others where it
  // reads neither block (a code that is not the one sent fails its checks at once).
  const Wide5 *const last = _last10.load(std::memory_order_relaxed);
  std::vector<const Wide5 *> order;
  if (last) order.push_back(last);
  for (const Wide5 *w : _wide)
    if (w != last && w->bits == 4) order.push_back(w);
  const Wide5 *read = nullptr;
  for (const Wide5 *w : order) {
    int broken[2], fixed[2];
    Wide5::Packet packet[2];
    for (int h = 0; h < 2; h++)
      broken[h] = w->decode(h, soft.data() + h * kBlockTones * 4, packet[h], &fixed[h]);
    const bool ok = packet[0].ok || packet[1].ok;
    if (ok || !out.wide) {  // (the first tried stands where none reads)
      out.wide = w;
      for (int h = 0; h < 2; h++) out.broken[h] = broken[h], out.fixed[h] = fixed[h], out.packet[h] = packet[h];
    }
    if (ok) {
      read = w;
      break;
    }
  }
  out.coded = out.wide != nullptr;
  if (read) _last10.store(read, std::memory_order_relaxed);
  if (out.bad[0] <= 150 || out.bad[1] <= 150)
    _carrier10.store(float(carrier + 0.2 * (eps - carrier)), std::memory_order_relaxed);
  return true;
}

}  // namespace ar8030
