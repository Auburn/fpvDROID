// SPDX-License-Identifier: GPL-2.0-or-later
#include "phy20.h"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace ar8030 {
namespace {

using cf = std::complex<float>;
using cd = std::complex<double>;
constexpr double kPi = 3.14159265358979323846;
constexpr int kDown = 25, kHalf = 250, kRun = 40;  // 40 MS/s to 22.4 is 14 for 25, 20 MS/s 28 for 25
constexpr double kSpacing = Phy20::kRate / Phy20::kSize;
constexpr int kEven = Phy20::kEdge;           // training tones: the even ones
constexpr int kSmooth = 25;                   // a side, of the channel's smoothing
constexpr int kBridge = 12;                   // training tones this near the DC tone are not used
constexpr int kMiddle = 25;                   // tones a side of the DC tone whose gain is followed
constexpr double kStepTime = 5.7e-6;          // a power reading is over this
constexpr size_t kLevels = 17500;             // 100 ms of them
constexpr int kGap = 9;                       // quiet readings that end a burst
                                              // (with a burst: 2 readings' samples before it and 16 after)
constexpr int kApart = 18;                    // tones from a symbol's pilot to its next
constexpr int kSearch = 10;                   // symbols the sync is found from
constexpr float kEnough = 0.75f;              // the worst symbol's pilots' agreement a burst is read at (a wrong place gives
                                              // less than 0.5; one poor symbol the error correction makes good)

inline int tone_of(int i) { return i < Phy20::kEdge ? i - Phy20::kEdge : i - Phy20::kEdge + 1; }
inline int bin_of(int k) { return (k + Phy20::kSize) % Phy20::kSize; }
inline int mod(int a, int n) { return ((a % n) + n) % n; }

struct Row {
  std::vector<uint16_t> data, pilot;  // places among the 1728 tones
  std::vector<float> sign;            // of each pilot
};
const std::vector<Row> &rows() {
  static const std::vector<Row> made = [] {
    int seq[2047];
    const char *seed = "01011011110";
    for (int i = 0; i < 2047; i++)
      seq[i] = i < 11 ? seed[i] - '0' : (seq[i - 2] + seq[i - 3] + seq[i - 10] + seq[i - 11]) & 1;
    std::vector<Row> out(Phy20::kRows);
    for (int j = 0; j < Phy20::kRows; j++) {
      const int p = j / 2;
      int phi, parity;
      if (j % 2 == 0) phi = 1903 + 1364 * p / 3, parity = p % 3 != 2;
      else phi = 1903 + (1364 * (p - 1) + 3 * 1364) / 3 - 1364 - (p % 3 == 1), parity = p % 3 == 2;  // (rounded down)
      int place = 0;
      for (int i = 0; i < Phy20::kTones; i++) {
        const int k = tone_of(i);
        if (mod(k, 9) != (8 + 3 * p) % 9) {
          out[j].data.push_back(uint16_t(i));
          continue;
        }
        if (mod(k, 2) == parity) {
          out[j].pilot.push_back(uint16_t(i));
          out[j].sign.push_back(seq[mod(phi + place, 2047)] ? 1.0f : -1.0f);
        }
        place++;
      }
    }
    return out;
  }();
  return made;
}

void fft(cf *x) {
  constexpr int kN = Phy20::kSize;
  struct Tables {
    float wr[kN], wi[kN];
    uint16_t to[kN];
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
  for (int i = 0; i < kN; i += 4) {  // the first two stages, which need no multiplying
    const float sr = re[i] + re[i + 1], si = im[i] + im[i + 1], dr = re[i] - re[i + 1], di = im[i] - im[i + 1];
    const float tr = re[i + 2] + re[i + 3], ti = im[i + 2] + im[i + 3], ur = re[i + 2] - re[i + 3], ui = im[i + 2] - im[i + 3];
    re[i] = sr + tr, im[i] = si + ti, re[i + 2] = sr - tr, im[i + 2] = si - ti;
    re[i + 1] = dr + ui, im[i + 1] = di - ur, re[i + 3] = dr - ui, im[i + 3] = di + ur;
  }
  for (int half = 4; half < kN; half *= 2)
    for (int i = 0; i < kN; i += 2 * half) {
      float *__restrict ar = re + i, *__restrict ai = im + i, *__restrict br = re + i + half, *__restrict bi = im + i + half;
      const float *wr = &t.wr[half], *wi = &t.wi[half];
      for (int j = 0; j < half; j++) {
        const float vr = br[j] * wr[j] - bi[j] * wi[j], vi = br[j] * wi[j] + bi[j] * wr[j];
        br[j] = ar[j] - vr, bi[j] = ai[j] - vi;
        ar[j] += vr, ai[j] += vi;
      }
    }
  for (int i = 0; i < kN; i++) x[i] = cf(re[i], im[i]);
}

double bessel0(double x) {
  double sum = 1, term = 1;
  for (int k = 1; k < 40; k++) term *= (x / 2 / k) * (x / 2 / k), sum += term;
  return sum;
}

// A quadratic fitted over 2 * kSmooth + 1 neighbours (the ends: over the first or last so many).
void smooth(const std::vector<double> &x, std::vector<double> &y) {
  const int n = int(x.size()), m = kSmooth, w = 2 * m + 1;
  y.resize(n);
  double s2 = 0, s4 = 0;
  for (int t = -m; t <= m; t++) s2 += double(t) * t, s4 += double(t) * t * t * t;
  const double det = w * s4 - s2 * s2;
  double kernel[2 * kSmooth + 1];  // (away from the ends the fit's middle is one weighted sum)
  for (int t = -m; t <= m; t++) kernel[t + m] = (s4 - s2 * t * t) / det;
  for (int i = 0; i < n; i++) {
    if (i >= m && i < n - m) {
      double sum = 0;
      const double *const from = &x[size_t(i - m)];
      for (int t = 0; t < w; t++) sum += from[t] * kernel[t];
      y[i] = sum;
      continue;
    }
    const int c = std::clamp(i, m, n - 1 - m), at = i - c;
    double a = 0, b = 0, d = 0;
    for (int t = -m; t <= m; t++) a += x[c + t], b += x[c + t] * t, d += x[c + t] * t * t;
    const double c0 = (s4 * a - s2 * d) / det, c2 = (w * d - s2 * a) / det, c1 = b / s2;
    y[i] = c0 + c1 * at + c2 * double(at) * at;
  }
}

void unwrap(std::vector<double> &a) {
  double off = 0, was = a.empty() ? 0 : a[0];
  for (size_t i = 1; i < a.size(); i++) {
    double d = a[i] - was;
    was = a[i];
    if (d > kPi) off -= 2 * kPi;
    else if (d < -kPi) off += 2 * kPi;
    a[i] += off;
  }
}

}  // namespace

Phy20::Phy20(double centre_hz, double rate, int width)
    : _fast(width == 40 ? 2 : 1), _rate(rate / _fast), _shift((kSignalHz - centre_hz) / _fast),
      _dc(int(std::lround(-_shift / kSpacing))), _up(int(std::lround(kRate * kDown / _rate))), _fourth(2 * kMiddle + 1), _power(2 * kMiddle + 1), _count(2 * kMiddle + 1) {
  // a low pass at 1/25 of the shared rate (560 MS/s: 11.2 MHz), Kaiser window (beta 5), gain _up
  std::vector<float> taps(2 * kHalf + 1);
  double total = 0;
  for (int i = -kHalf; i <= kHalf; i++) {
    const double s = i ? std::sin(kPi * i / kDown) / (kPi * i) : 1.0 / kDown, r = double(i) / kHalf;
    total += taps[i + kHalf] = float(s * bessel0(5 * std::sqrt(1 - r * r)) / bessel0(5));
  }
  _phases.assign(size_t(_up) * kRun, 0.0f);
  for (int q = 0; q < _up; q++)
    for (int k = 0; 2 * kHalf - q - k * _up >= 0; k++)
      _phases[size_t(q) * kRun + k] = float(taps[2 * kHalf - q - k * _up] * _up / total);
  _step = 2 * int(std::lround(kStepTime * _rate / 2));
  _mixer.resize(size_t(_rate / 5000));  // (the shift taken to the nearest 5 kHz)
  const double step = -2 * kPi * std::round(_shift / 5000) / double(_mixer.size());
  for (size_t i = 0; i < _mixer.size(); i++) _mixer[i] = cf(std::polar(1.0, step * double(i)));
}

// The stretch moved to the signal's centre and resampled; output n lies at input n * 25 / 14.
void Phy20::bring(const cf *x, size_t n, std::vector<cf> &y) const {
  std::vector<float> re(n + kRun, 0.0f), im(n + kRun, 0.0f);
  cd mean = 0;
  for (size_t at = 0; at < n; at += 1024) {
    float sr = 0, si = 0;
    for (size_t i = at; i < std::min(n, at + 1024); i++) sr += x[i].real(), si += x[i].imag();
    mean += cd(sr, si);
  }
  const float dr = float(mean.real() / double(std::max<size_t>(n, 1))), di = float(mean.imag() / double(std::max<size_t>(n, 1)));
  for (size_t at = 0; at < n; at += _mixer.size()) {
    const size_t count = std::min(n - at, _mixer.size());
    const cf *const from = x + at, *const m = _mixer.data();
    float *__restrict const r = re.data() + at, *__restrict const q = im.data() + at;
    for (size_t i = 0; i < count; i++) {
      const float xr = from[i].real() - dr, xi = from[i].imag() - di;
      r[i] = xr * m[i].real() - xi * m[i].imag(), q[i] = xr * m[i].imag() + xi * m[i].real();
    }
  }
  // Output o is at o * 25 on the grid the two rates share (14 to an input); `first` is the first input its taps take,
  // q how far after the taps' own start that one lies.
  const int lead = kHalf / _up;  // inputs before the output's place that the filter reaches
  const long long count = std::max<long long>(0, (static_cast<long long>(n) - 2 * lead - 1) * _up / kDown + 2);
  y.resize(size_t(count));
  long long first = -lead, o = 0;
  int q = int(first * _up + kHalf);
  const int taps_used = (((2 * kHalf) / _up + 1) + 7) & ~7;  // 24 at 20 MS/s instead of 40 (saves 40% MACs)
  for (; first + 2 * lead < static_cast<long long>(n) && o < count; o++) {
    const float *h = &_phases[size_t(q) * kRun];
    float sr[8] = {}, si[8] = {};  // (eight sums side by side: what compilers can do at once)
    if (first >= 0) {
      const float *const r = re.data() + first, *const m = im.data() + first;
      for (int k = 0; k < taps_used; k += 8)
        for (int l = 0; l < 8; l++) sr[l] += r[k + l] * h[k + l], si[l] += m[k + l] * h[k + l];
    } else {
      for (int k = int(-first); k < taps_used; k++) sr[0] += re[first + k] * h[k], si[0] += im[first + k] * h[k];
    }
    for (int l = 4; l < 8; l++) sr[l - 4] += sr[l], si[l - 4] += si[l];
    y[size_t(o)] = cf((sr[0] + sr[2]) + (sr[1] + sr[3]), (si[0] + si[2]) + (si[1] + si[3]));
    q -= kDown;
    while (q < 0) q += _up, first++;
  }
  y.resize(size_t(o));
}

// Where the symbols start, from how like each symbol's prefix is to its end; and the two ends' frequency offset, within
// half a tone.
bool Phy20::timing(const std::vector<cf> (&y)[2], int antennas, int &start, double &offset) const {
  const int lo = int(350e-6 * kRate), n = int(y[0].size());
  if (n < lo + kRows * kSymbol) return false;
  std::vector<cd> corr(kSymbol);
  std::vector<double> score(kSymbol);
  std::vector<int> count(kSymbol);
  cd c = 0;
  double e1 = 0, e2 = 0;
  const auto add = [&](int i, double s) {
    for (int a = 0; a < antennas; a++) {
      c += s * cd(y[a][i] * std::conj(y[a][i + kSize]));
      e1 += s * std::norm(y[a][i]), e2 += s * std::norm(y[a][i + kSize]);
    }
  };
  for (int i = lo; i < lo + kPrefix; i++) add(i, 1);
  const int hi = std::min(n, lo + kSearch * kSymbol + kSize);
  for (int i = lo; i + kPrefix + kSize < hi; i++) {
    const int slot = i % kSymbol;
    score[slot] += std::abs(c) / std::sqrt(std::max(e1 * e2, 1e-30)), count[slot]++;
    corr[slot] += c;
    add(i, -1), add(i + kPrefix, 1);
  }
  int best = 0;
  for (int s = 1; s < kSymbol; s++)
    if (score[s] * std::max(count[best], 1) > score[best] * std::max(count[s], 1)) best = s;
  if (!count[best] || score[best] / count[best] < 0.6) return false;
  offset = -std::arg(corr[best]) * kRate / (2 * kPi * kSize);
  // the first symbol after the preamble: 2.9 transforms in, at this place in the symbol
  start = best + int(std::ceil((2.9 * kSize - best) / kSymbol)) * kSymbol;
  return true;
}

// The 26 symbols' tones, each antenna undone by its channel and put right on the pilots, then the two weighed together.
// Returns how well the worst symbol's pilots agree.
float Phy20::read(const std::vector<cf> (&y)[2], int antennas, int start, double offset, std::vector<cf> &tones) const {
  if (start - 2 * kSize < 0 || start + kPrefix + (kRows - 1) * kSymbol + kSize > int(y[0].size())) return 0;
  std::vector<cf> turns(kSize);  // the offset's turn within a transform: the same in every one
  {
    const cd step = std::polar(1.0, -2 * kPi * offset / kRate);
    cd turn = 1;
    for (cf &t : turns) t = cf(turn), turn *= step;
  }
  const auto transform = [&](int a, int at, cf *out) {
    const cf first = cf(std::polar(1.0, -2 * kPi * offset * (at - start) / kRate));
    const float fr = first.real(), fi = first.imag();
    const cf *const x = &y[a][size_t(at)], *const t = turns.data();
    for (int i = 0; i < kSize; i++) {
      const float tr = t[i].real() * fr - t[i].imag() * fi, ti = t[i].real() * fi + t[i].imag() * fr;
      out[i] = cf(x[i].real() * tr - x[i].imag() * ti, x[i].real() * ti + x[i].imag() * tr);
    }
    fft(out);
  };
  Channel ch[2];
  std::vector<cf> w[2] = {std::vector<cf>(kSize), std::vector<cf>(kSize)};
  for (int a = 0; a < antennas; a++) {
    transform(a, start - 2 * kSize, w[0].data());
    transform(a, start - kSize, w[1].data());
    std::vector<int> at;
    std::vector<double> amp, phase, amp_s, phase_s;
    double noise = 1e-12;
    for (int i = 0; i < kEven + 1; i++) {
      const int k = 2 * i - kEdge;
      if (!k) continue;
      const cf one = w[0][bin_of(k)], two = w[1][bin_of(k)];
      noise += std::norm(one - two) / 2 / kEven;
      if (std::abs(k - _dc) <= kBridge) continue;
      const cf v = (one + two) * 0.5f;
      at.push_back(k);
      amp.push_back(std::abs(v) / std::sqrt(2.0));
      phase.push_back(std::arg(v * v));  // squared: the training's own signs drop out
    }
    unwrap(phase);
    for (double &p : phase) p /= 2;
    smooth(amp, amp_s);
    smooth(phase, phase_s);
    ch[a].undo.resize(kTones), ch[a].weigh.resize(kTones);
    size_t j = 0;
    for (int i = 0; i < kTones; i++) {
      const int k = tone_of(i);
      while (j + 2 < at.size() && at[j + 1] < k) j++;
      const double f = std::clamp(double(k - at[j]) / (at[j + 1] - at[j]), 0.0, 1.0);
      const double g = std::max(amp_s[j] + f * (amp_s[j + 1] - amp_s[j]), 1e-9);
      const double p = phase_s[j] + f * (phase_s[j + 1] - phase_s[j]);
      ch[a].undo[i] = cf(std::polar(1.0 / g, -p));
      ch[a].weigh[i] = float(g * g / noise);
    }
  }
  tones.assign(size_t(kRows) * kTones, cf(0, 0));
  float worst = 1;
  std::vector<cf> spec(kSize), eq(kTones), v;
  std::vector<float> used(kTones);  // the two antennas' weights in this symbol, a tone
  for (int j = 0; j < kRows; j++) {
    std::fill(used.begin(), used.end(), 0.0f);
    const Row &row = rows()[j];
    const int n = int(row.pilot.size());
    cf *const out = &tones[size_t(j) * kTones];
    float agree = 0;
    for (int a = 0; a < antennas; a++) {
      transform(a, start + kPrefix + j * kSymbol, spec.data());
      for (int i = 0; i < kTones; i++) eq[i] = spec[bin_of(tone_of(i))] * ch[a].undo[i];
      // a line through the pilots' phases: the common turn, and the timing's tilt
      // (First roughly, from all the pilots together: from each to the next, then their sum. Following the phase from
      // pilot to pilot instead goes wrong by a whole turn at one bad pilot, and the symbol was lost.)
      cd next = 0, all = 0;
      for (int i = 0; i + 1 < n; i++)
        if (tone_of(row.pilot[i + 1]) - tone_of(row.pilot[i]) == kApart)
          next += cd(eq[row.pilot[i + 1]] * std::conj(eq[row.pilot[i]])) * double(row.sign[i] * row.sign[i + 1]);
      const double tilt0 = std::arg(next) / kApart;
      for (int i = 0; i < n; i++) all += cd(eq[row.pilot[i]]) * (double(row.sign[i]) * std::polar(1.0, -tilt0 * tone_of(row.pilot[i])));
      const double turn0 = std::arg(all);
      double s1 = 0, sk = 0, sp = 0, skk = 0, skp = 0;
      for (int i = 0; i < n; i++) {
        const double k = tone_of(row.pilot[i]);
        // (polar's size must not be negative: Android's library then gives no number at all, and nothing was read there)
        const double ph = std::arg(cd(eq[row.pilot[i]]) * (double(row.sign[i]) * std::polar(1.0, -tilt0 * k - turn0)));
        if (std::abs(ph) > 1) continue;  // (a bad one)
        s1 += 1, sk += k, sp += ph, skk += k * k, skp += k * ph;
      }
      const double det = s1 * skk - sk * sk, more = s1 > n / 2 && det > 0 ? (s1 * skp - sk * sp) / det : 0;
      const double tilt = tilt0 + more, turn = turn0 + (s1 > n / 2 ? (sp - more * sk) / s1 : 0);
      // (in runs of 32 tones: a run's first turn, times a table's)
      static_assert(kEdge % 32 == 0);
      cf fine[32];
      for (int i = 0; i < 32; i++) fine[i] = cf(std::polar(1.0, -tilt * i));
      for (int at = 0; at < kTones; at += 32) {
        const cf r = cf(std::polar(1.0, -(turn + tilt * tone_of(at))));
        cf *const to = &eq[size_t(at)];
        for (int i = 0; i < 32; i++) {
          const float tr = r.real() * fine[i].real() - r.imag() * fine[i].imag(), ti = r.real() * fine[i].imag() + r.imag() * fine[i].real();
          to[i] = cf(to[i].real() * tr - to[i].imag() * ti, to[i].real() * ti + to[i].imag() * tr);
        }
      }
      cf sum = 0;
      float size = 0;
      for (int i = 0; i < n; i++) {
        const cf p = eq[row.pilot[i]] * row.sign[i];
        sum += p, size += std::abs(p);
      }
      agree = std::max(agree, std::abs(sum) / std::max(size, 1e-15f));
      const float scale = std::max({sum.real() / n, 0.08f * size / n, 1e-15f});
      // An antenna whose pilots disagree in this symbol is not to be believed there: its scale is then small, and
      // would raise it over the other one (20 MHz: half of a burst was lost that way, either antenna alone reading it).
      const float said = std::abs(sum) / std::max(size, 1e-15f), trust = said * said * said * said + 1e-6f;
      for (int i = 0; i < kTones; i++) out[i] += eq[i] * (trust * ch[a].weigh[i] / scale), used[i] += trust * ch[a].weigh[i];
    }
    for (int i = 0; i < kTones; i++) out[i] /= std::max(used[i], 1e-15f);
    worst = std::min(worst, agree);
    if (worst < 0.5f) break;  // not this timing: leave off
  }
  return worst;
}

// The tones beside the adapter's DC: a complex gain each, from the fourth power of 16-QAM (which is negative and real
// when the gain is 1), followed from tone to tone outwards and from burst to burst.
void Phy20::middle(std::vector<cf> &tones) {
  for (int at = 0; at <= 2 * kMiddle; at++) _fourth[at] *= 0.9, _power[at] *= 0.9, _count[at] *= 0.9;
  for (int j = 2; j < kRows; j++)
    for (const uint16_t i : rows()[j].data) {
      const int at = tone_of(i) - _dc + kMiddle;
      if (at < 0 || at > 2 * kMiddle) continue;
      const cd z = cd(tones[size_t(j) * kTones + i]);
      _fourth[at] += z * z * z * z, _power[at] += std::norm(z), _count[at] += 1;
    }
  std::vector<cf> gain(2 * kMiddle + 1, cf(1, 0));
  // from the outer tones, where the gain is near 1, inwards: of the four angles the one nearest the neighbour's
  for (const int dir : {1, -1}) {
    cd near = 1;
    for (int at = dir > 0 ? 0 : 2 * kMiddle; dir > 0 ? at <= kMiddle : at > kMiddle; at += dir) {
      if (_count[at] > 0) {
        double angle = std::arg(-_fourth[at]) / 4;
        angle += std::round((std::arg(near) - angle) / (kPi / 2)) * (kPi / 2);
        near = std::polar(std::sqrt(std::max(_power[at] / _count[at], 1e-6)), angle);
      }
      gain[at] = cf(near);
    }
  }
  for (int j = 2; j < kRows; j++)
    for (const uint16_t i : rows()[j].data) {
      const int at = tone_of(i) - _dc + kMiddle;
      if (at >= 0 && at <= 2 * kMiddle) tones[size_t(j) * kTones + i] /= gain[at];
    }
}

// 16-QAM, Gray: an axis's first bit is its sign, the second whether it is an inner level.
void Phy20::soften(const std::vector<cf> &tones, Burst &out) const {
  const float unit = float(1 / std::sqrt(10.0));
  // positive for a 1: how much nearer the 1 levels are than the 0 ones (levels 00 01 11 10)
  const auto say = [](float zero, float one) {
    float l = (zero - one) * 8.0f;
    l = l < -10.0f ? -10.0f : l;
    l = l > 10.0f ? 10.0f : l;
    l *= 12.7f;
    return int32_t(l + (l < 0 ? -0.5f : 0.5f));
  };
  const auto less = [](float a, float b) { return a < b ? a : b; };
  float v[2 * kData];
  int32_t outer[2 * kData], inner[2 * kData];
  for (int h = 0; h < 2; h++) {
    out.soft[h].assign(kSoft, 0);
    int8_t *to = out.soft[h].data();
    for (int j = 2 + kHalfRows * h; j < 2 + kHalfRows * (h + 1); j++)
    {
      const std::vector<uint16_t> &data = rows()[j].data;
      const cf *const row = &tones[size_t(j) * kTones];
      for (int i = 0; i < kData; i++) v[2 * i] = row[data[i]].real(), v[2 * i + 1] = row[data[i]].imag();
      for (int i = 0; i < 2 * kData; i++) {
        const float e0 = v[i] + 3 * unit, e1 = v[i] + unit, e2 = v[i] - unit, e3 = v[i] - 3 * unit;
        const float d0 = e0 * e0, d1 = e1 * e1, d2 = e2 * e2, d3 = e3 * e3;
        outer[i] = say(less(d0, d1), less(d2, d3)), inner[i] = say(less(d0, d3), less(d1, d2));
      }
      for (int i = 0; i < 2 * kData; i++) to[2 * i] = int8_t(outer[i]), to[2 * i + 1] = int8_t(inner[i]);
      for (int i = 0; i < kData; i++)
        if (std::abs(tone_of(data[i]) - _dc) <= 2) std::fill_n(to + 4 * i, 4, int8_t(0));  // (under the adapter's own DC: no say)
      to += 4 * kData;
    }
  }
}

// What can be done for several bursts at once: resampling, the sync and the symbols' tones.
Phy20::Read Phy20::acquire(const cf *a, const cf *b, size_t n, double near) const {
  Read out;
  for (const cf *const x : {a, b}) {
    if (!x || !n) continue;
    cd sum = 0;
    double square = 0;
    for (size_t i = 0; i < n; i++) sum += cd(x[i]), square += std::norm(x[i]);
    out.level = std::max(out.level, float(std::sqrt(std::max(0.0, square / double(n) - std::norm(sum / double(n))))));
  }
  std::vector<cf> y[2];
  const int antennas = b ? 2 : 1;
  bring(a, n, y[0]);
  if (b) bring(b, n, y[1]);
  int start = 0;
  double offset = 0;
  if (!timing(y, antennas, start, offset)) return out;
  std::vector<cf> tones;
  // The oscillators drift slowly: the whole tones the offset is out by are most likely those of the burst before.
  const double likely = offset + std::round((near - offset) / kSpacing) * kSpacing;
  out.coherence = read(y, antennas, start, likely, out.tones), out.offset = likely;
  if (out.coherence > kEnough) return out;
  for (const int symbol : {0, -1, 1}) {
    for (const int bin : {0, 1, -1, 2, -2, 3, -3, 4, -4, 5, -5}) {
      const float got = read(y, antennas, start + symbol * kSymbol, offset + bin * kSpacing, tones);
      if (got > out.coherence) out.coherence = got, out.offset = offset + bin * kSpacing, out.tones.swap(tones);
      if (out.coherence > kEnough) return out;
    }
  }
  return out;
}

// What goes burst by burst, in order: the centre tones' gains are followed from one to the next.
bool Phy20::finish(Read &read, Burst &out) {
  if (read.coherence <= kEnough) return false;
  out.coherence = read.coherence, out.level = read.level;
  _offset = read.offset;
  middle(read.tones);
  soften(read.tones, out);
  return true;
}

bool Phy20::demodulate(const cf *a, const cf *b, size_t n, Burst &out) {
  Read read = acquire(a, b, n, _offset);
  return finish(read, out);
}

void Phy20::deliver(const Sink &sink, size_t keep) {
  while (!_ahead.empty() &&
         (_ahead.size() > keep || _ahead.front().second.wait_for(std::chrono::seconds(0)) == std::future_status::ready)) {
    Burst burst;
    burst.time = _ahead.front().first;
    Read read = _ahead.front().second.get();
    _ahead.pop_front();
    if (finish(read, burst)) _bursts++, sink(burst);
    else _unread++;
  }
}

// Bursts are found by their power in the signal's band (pairs of samples summed at the signal's frequency).
void Phy20::feed(const cf *a, const cf *b, size_t n, const Sink &sink) {
  _a.insert(_a.end(), a, a + n);
  if (b) _b.insert(_b.end(), b, b + n);
  const uint64_t end = _base + _a.size();
  const int group = int(std::lround(_rate / 20e6));  // samples summed: 2 at 40 MS/s, 1 at 20 (all of it is the signal)
  const int kStep = _step, kBefore = 2 * _step, kAfter = 16 * _step;
  const cf turn = cf(std::polar(1.0, -2 * kPi * _shift / _rate));
  for (; (_next + 1) * kStep <= end; _next++) {
    const uint64_t at = _next * kStep;
    float power = 0;
    for (const std::vector<cf> *const from : {&_a, &_b}) {
      if (from->empty()) continue;
      const cf *const x = &(*from)[at - _base];
      cf mean(0, 0);
      for (int i = 0; i < kStep; i++) mean += x[i];
      mean /= float(kStep);
      for (int i = 0; i + group <= kStep; i += group)
        power += group == 1 ? std::norm(x[i] - mean) : std::norm((x[i] - mean) + (x[i + 1] - mean) * turn);
    }
    // Exact silence is no level of the air (an adapter that sends hears nothing meanwhile).
    if (power > 0) {
      if (_levels.size() < kLevels) _levels.push_back(power);
      else _levels[_level_at] = power, _level_at = (_level_at + 1) % kLevels;
    }
    if ((_next & 1023) == 1023 && !_levels.empty()) {
      std::vector<float> s = _levels;
      std::nth_element(s.begin(), s.begin() + s.size() / 10, s.end());
      // Between the quiet and the bursts, which are on the air half the time. Three times the quiet alone is too low when
      // the quiet itself comes and goes: noise began a burst before its time, and it was cut out wrongly and not read
      // (a fifth of them, 2026-12-24).
      const float floor = s[s.size() / 10];
      std::nth_element(s.begin(), s.begin() + s.size() * 4 / 5, s.end());
      const float top = s[s.size() * 4 / 5];
      _threshold = std::max({3 * floor, std::sqrt(floor * top), top / 50});
    }
    if (power > _threshold) {
      if (!_on && _seen_off) _on = true, _on_at = at, _run.clear();
      if (_on) _run.push_back(power);
      _quiet = 0;
    } else {
      _seen_off = true;
      if (_on) _run.push_back(power);
      if (_on && ++_quiet >= kGap) {
        // Its edges by its own level (three quarters up its readings): noise just before it or after is not part of it.
        std::vector<float> s = _run;
        std::nth_element(s.begin(), s.begin() + s.size() * 3 / 4, s.end());
        const float edge = s[s.size() * 3 / 4] / 8;
        size_t first = 0, last = _run.size();
        const auto loud = [&](size_t i) { return _run[i] > edge && _run[std::min(i + 1, _run.size() - 1)] > edge; };
        while (first + 1 < last && !loud(first)) first++;
        while (last > first + 1 && _run[last - 1] <= edge) last--;
        const uint64_t start = _on_at + first * uint64_t(kStep), stop = _on_at + last * uint64_t(kStep);
        const double length = double(stop - start) / _rate;
        if (length > 2.4e-3 && length < 4.5e-3) _pending.push_back({start, stop});
        _on = false;
      }
    }
  }
  size_t done = 0;
  for (; done < _pending.size() && _pending[done].second + kAfter <= end; done++) {
    const uint64_t from = std::max(_base, _pending[done].first - std::min<uint64_t>(kBefore, _pending[done].first));
    const size_t at = size_t(from - _base), count = size_t(_pending[done].second + kAfter - from);
    const bool two = !_b.empty();
    std::vector<cf> xa(_a.begin() + at, _a.begin() + at + count), xb;
    if (two) xb.assign(_b.begin() + at, _b.begin() + at + count);
    _ahead.push_back({double(_pending[done].first) / (_rate * _fast),
                      Pool::run([this, xa = std::move(xa), xb = std::move(xb), two, near = _offset] {
                        return acquire(xa.data(), two ? xb.data() : nullptr, xa.size(), near);
                      })});
    deliver(sink, kAhead);
  }
  _pending.erase(_pending.begin(), _pending.begin() + done);
  // keep what a burst under way or one waiting will need
  uint64_t keep = _next * kStep;
  if (_on) keep = std::min(keep, _on_at);
  if (!_pending.empty()) keep = std::min(keep, _pending.front().first);
  keep -= std::min<uint64_t>(keep, kBefore + uint64_t(kGap) * kStep);
  if (keep > _base + 1000000) {
    const size_t drop = size_t(keep - _base);
    _a.erase(_a.begin(), _a.begin() + drop);
    if (!_b.empty()) _b.erase(_b.begin(), _b.begin() + drop);
    _base = keep;
  }
}

}  // namespace ar8030
