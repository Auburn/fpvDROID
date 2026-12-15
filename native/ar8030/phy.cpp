// SPDX-License-Identifier: GPL-2.0-or-later
#include "phy.h"
#include "fastmath.h"

#include <chrono>
#include <algorithm>
#include <cmath>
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
void equalise(const std::vector<cf> (&S)[2], const float (&noise)[2], std::vector<cf> &Y, std::array<float, kTones> &sure) {
  static const auto hann = [] {
    std::array<float, 11> h;
    for (int i = 0; i < 11; i++) h[i] = float(0.5 - 0.5 * std::cos(2 * kPi * i / 10));
    return h;
  }();
  static const auto box = [] {
    std::array<float, 15> h;
    h.fill(1.0f / 15);
    return h;
  }();
  cf H[2][kTones];
  for (int ant = 0; ant < 2; ant++) {
    const cf *X1 = &S[ant][kTones], *X2 = &S[ant][2 * kTones];
    cf q[kTones], qs[kTones];
    float p[kTones], ps[kTones];
    for (int i = 0; i < kTones; i++) q[i] = X1[i] * X1[i] + X2[i] * X2[i], p[i] = (std::norm(X1[i]) + std::norm(X2[i])) / 2;
    smooth(q, qs, hann.data(), 11);
    smooth(p, ps, box.data(), 15);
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
void Phy::wide(const cf *Y, const WideLayout &w, const float *sure, Burst &out) const {
  static thread_local std::array<cf, kDataSymbols * kWideDataTones> z;
  // Each symbol's power before it is brought to one: a lost bank reaches here as a run of zeros, which that step would
  // make into a full-strength symbol of noise, and the code would take its bits for sure ones.
  static thread_local std::array<float, kDataSymbols> symbol_power;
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
  }
  const bool four = w.bits == 4;
  const float inner = four ? float(1 / std::sqrt(10.0)) : float(1 / std::sqrt(2.0)), border = four ? 2 * inner : 0;
  const auto level = [&](float x) {
    const float a = four && std::fabs(x) > border ? 3 * inner : inner;
    return x < 0 ? -a : a;
  };
  for (int s = 0; s < kDataSymbols; s++) {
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
  }
  out.wide = &w;
  // in doubt: a value within a sixth of the way to the next point of the line between them
  const float margin = inner / 6;
  for (int h = 0; h < 2; h++) {
    int bad = 0, n = 0;
    out.wbits[h].fill(0);
    const auto put = [&](bool v) {
      if (v) out.wbits[h][n >> 3] |= uint8_t(0x80 >> (n & 7));
      n++;
    };
    const auto doubtful = [&](float x) {
      return std::fabs(x) < margin || (four && std::fabs(std::fabs(x) - border) < margin);
    };
    for (int i = h * kDataSymbols / 2 * kWideDataTones; i < (h + 1) * kDataSymbols / 2 * kWideDataTones; i++) {
      const float re = z[i].real(), im = z[i].imag();
      bad += doubtful(re) || doubtful(im);
      put(re > 0);
      if (four) put(std::fabs(re) < border);
      put(im > 0);
      if (four) put(std::fabs(im) < border);
    }
    out.bad[h] = bad;
    out.clean[h] = bad == 0;
    Code *const code = _codes[w.mcs & 7];
    if (!code) continue;
    static thread_local std::vector<int8_t> soft;
    soft.resize(size_t(n));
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
      value(re, k);
      if (four) value(border - std::fabs(re), k);
      value(im, k);
      if (four) value(border - std::fabs(im), k);
    }
    out.coded = true;
    out.broken[h] = code->correct(h, soft.data(), out.wbits[h].data(), &out.fixed[h]);
  }
}

Phy::Phy(const Layout10 &ten, double centre_hz, int shift_tones, double rate)
    : _ten(&ten), _rate(rate), _up(rate == kRate ? 14 : 7), _mix_hz(kSignalHz - (centre_hz + shift_tones * kSpacing)) {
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

Phy::Phy(const Layout &maps, double centre_hz, int shift_tones, std::vector<const WideLayout *> wide)
    : _maps(&maps), _wide(std::move(wide)), _mix_hz(kSignalHz - (centre_hz + shift_tones * kSpacing)) {
  resampler();
  band(4);
  // (every rate has the same pilots)
  if (_wide.empty()) return;
  const WideLayout *const w = _wide.front();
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
    _locked = ++_misses < 45 ? due : 0;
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
      const bool found = _ten ? demodulate10(ya, yb, start, b) : demodulate(ya, yb, start, b);
      return std::make_pair(found, b);
    }));
    deliver(sink, kAhead);
    return true;
  }
  deliver(sink, 0);  // (those before it first)
  if (!(_ten ? demodulate10(ya, yb, start, b) : demodulate(ya, yb, start, b))) return false;
  if (due && b.bad[0] > 40 && b.bad[1] > 40) return false;  // nothing there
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

bool Phy::demodulate(const std::vector<cf> &ya, const std::vector<cf> &yb, int start, Burst &out) const {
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
  eps += std::round(_carrier.load(std::memory_order_relaxed) - eps);
  const auto follow = [&] {
    if (!out.unread && (out.bad[0] <= 40 || out.bad[1] <= 40)) {
      const double c = _carrier.load(std::memory_order_relaxed);
      _carrier.store(float(c + 0.2 * (eps - c)), std::memory_order_relaxed);
    }
  };

  // both antennas' used tones
  static thread_local std::vector<cf> S[2];
  float noise[2];
  for (int ant = 0; ant < 2; ant++) {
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
  }

  static thread_local std::vector<cf> Y, Y0;
  static thread_local std::array<float, kTones> sure, other;
  equalise(S, noise, Y, sure);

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
  equalise(T, noise, Y0, other);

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
    const WideLayout *rate = nullptr;
    float best = 0;
    for (const WideLayout *w : _wide) {
      float score = 0;
      int wrong = 0;
      for (const WideLayout::Mark &m : w->header) {
        const float v = Y[kTones + m.at].real() * (m.bit ? 1.0f : -1.0f);
        score += v, wrong += v < 0;
      }
      if (wrong <= 1 && (!rate || score > best)) rate = w, best = score;
    }
    if (rate) {
      wide(Y.data(), *rate, sure.data(), out);
    } else {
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

// A 10 MHz burst at MCS 6. The two blocks of tbits[] have every tone of every symbol; the layout says which carry data.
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

bool Phy::demodulate10(const std::vector<cf> &ya, const std::vector<cf> &yb, int start, Burst &out) const {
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
  eps += std::round(carrier - eps);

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

  // each antenna's channel from the two header symbols (their squares drop the data)
  static const auto hann = [] {
    std::array<float, 11> h;
    for (int i = 0; i < 11; i++) h[i] = float(0.5 - 0.5 * std::cos(2 * kPi * i / 10));
    return h;
  }();
  static const auto box = [] {
    std::array<float, 15> h;
    h.fill(1.0f / 15);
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
    smooth(q.data(), qs.data(), hann.data(), 11, kTones10);
    smooth(p.data(), ps.data(), box.data(), 15, kTones10);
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
  double match = 0;  // the burst's own sign, against symbol 0 as the layout knows it
  for (int i = 0; i < kTones10; i++) match += std::real(std::conj(_ten->reference[i]) * Y[i]);
  if (match < 0)
    for (cf &v : Y) v = -v;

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
      // (the pilots' sign convention and the layout's may differ by half a turn: nearest to where it was)
      turn += std::nearbyint((prev - turn) / kPi) * kPi;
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

  out.ten = _ten;
  const float border = 2 * inner, margin = inner / 6;
  const auto doubtful = [&](float x) { return std::fabs(x) < margin || std::fabs(std::fabs(x) - border) < margin; };
  int bad[2] = {0, 0};
  for (uint32_t at : _ten->used) {
    const cf v = Z[at];
    bad[at >= uint32_t(kDataSymbols / 2 * kTones10)] += doubtful(v.real()) || doubtful(v.imag());
  }
  // how sure each tone is, for the code: its strength on the aerials against the burst's mean
  static thread_local std::vector<float> sure;
  static thread_local std::vector<int8_t> soft;
  Code *const code = _codes[_ten->mcs & 7];
  if (code) {
    sure.resize(kTones10);
    float mean = 0;
    for (int i = 0; i < kTones10; i++)
      sure[i] = std::norm(H[0][i]) / noise[0] + std::norm(H[1][i]) / noise[1], mean += sure[i];
    for (float &v : sure) v = std::min(v / (mean / kTones10 + 1e-20f), 2.0f) * (32 / inner);
    soft.resize(size_t(kBlock10));
  }
  for (int h = 0; h < 2; h++) {
    out.bad[h] = bad[h];
    out.clean[h] = bad[h] == 0;
    out.tbits[h].fill(0);
    static_assert(kTones10 % 2 == 0);
    const auto four = [&](cf v) {
      return unsigned(v.real() > 0) << 3 | unsigned(std::fabs(v.real()) < border) << 2 | unsigned(v.imag() > 0) << 1 |
             unsigned(std::fabs(v.imag()) < border);
    };
    uint8_t *to = out.tbits[h].data();
    for (int i = h * kDataSymbols / 2 * kTones10; i < (h + 1) * kDataSymbols / 2 * kTones10; i += 2)
      *to++ = uint8_t(four(Z[i]) << 4 | four(Z[i + 1]));
    if (code) {
      int8_t *q = soft.data();
      const int first_tone = h * kDataSymbols / 2 * kTones10;
      for (int i = 0; i < kDataSymbols / 2 * kTones10; i++) {
        const cf v = Z[size_t(first_tone + i)];
        const float k = sure[i % kTones10];
        const float at[4] = {v.real(), border - std::fabs(v.real()), v.imag(), border - std::fabs(v.imag())};
        for (int b = 0; b < 4; b++) *q++ = int8_t(std::clamp(at[b] * k, -127.0f, 127.0f));
      }
      out.coded = true;
      out.broken[h] = code->correct(h, soft.data(), out.tbits[h].data(), &out.fixed[h]);
    }
  }
  if (out.bad[0] <= 150 || out.bad[1] <= 150)
    _carrier10.store(float(carrier + 0.2 * (eps - carrier)), std::memory_order_relaxed);
  return true;
}

}  // namespace ar8030
