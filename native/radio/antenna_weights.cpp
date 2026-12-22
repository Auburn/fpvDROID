// The two antennas' weights where part of their noise is shared: see antenna_weights.h.
#include "antenna_weights.h"

#include <algorithm>
#include <cmath>

namespace kp {

namespace {
using cd = AntennaWeights::cd;
constexpr int kN = static_cast<int>(AntennaWeights::kPoints);

// (Where no figure is given, a number was chosen on two weak flights, by eye or by the bench, and nothing there hangs on it:
// at half or twice as much the weights are the same to 25 dB and more.)
//
// The carrier's band: so far either side of it (a sync tip lies 2.7 MHz under it, white as far over), without the
// bins about the stream's 0 Hz, where the adapter's DC is (the window spreads it over three, whatever their width).
constexpr double kBandMhz = 5, kDcMhz = 0.75;
// The noise's groups: this wide (half of it at 20 MS/s, where there is little room), so far from the carrier or more (at
// 20 MS/s less, or a stream tuned beside its carrier has them all on one side of it) and no further, and clear of the
// DC and of the stream's edges (a share of its rate).
constexpr double kGroupMhz = 1.25, kClearMhz = 7, kClear20Mhz = 6, kReachMhz = 17, kDcNoiseMhz = 1.75, kEdge = 0.46;
constexpr double kWideFs = 30;  // (MS/s: the rates over this are the 40)

// The band's average: ~5 blocks (130 us at 40 MS/s).
constexpr double kFollow = 0.2;
// The noise's: every kLearnEvery blocks (a bank; at first every block), over kLong of those (25 ms at 40 MS/s). A look
// with the signal kLoud times over the noise counts half, a stronger one less: its skirts are in the groups. What is
// learned is forgotten over kForget times that long all the same: read against a wrong noise, anything looks strong.
// (Without that a flight's first half second was combined a sample out of step.) How much noise there is in all follows
// a look by kLevelLeast at least.
constexpr size_t kLearnEvery = 8, kSettle = 4 * kLearnEvery;
constexpr double kLong = 125, kLoud = 100, kForget = 4, kLevelLeast = 0.05;
// The noise has changed (a burst, another gain) when through some weights it is this many times what was learned, against
// through others: from there it is learned anew, by kAnew a look.
constexpr double kChanged = 2.5, kAnew = 0.5;
// A group this many times over the quietest is a neighbour's carrier more than noise, and counts for little.
constexpr double kStandsOut = 2;
// The least noise a path can have, its ADC's steps (1/6 of a count squared a sample), in a bin of a stretch: what a path
// that is silent counts for.
constexpr double kLeastNoise = kN * 0.375 / 6;
// The coherence taken for a little less than it reads (an error in it costs more on the high side), and at most.
constexpr double kSafe = 0.98, kMostShared = 0.95;
// A signal this many times over the noise by weights that do not know of the shared part: that part counts half (20 dB).
constexpr double kPlainDoes = 100;
// The straight line through the groups is held level by this much of their weight: from one side of the carrier alone its
// slope is a guess.
constexpr double kLevelled = 0.05;
// The noise's delay between the paths is seen on either side of the carrier alone, and nearest it only at some distance: a
// delay has a fainter double some 40 to 70 ns off, at the other sign of the coherence. Two kinds are to be told apart:
//  - an offset of the paths that is not undone, or wrongly: a whole number of samples (to kWhole). It makes the groups'
//    coherences add up higher than its double does, if by little at 20 MS/s, where they are close together: by kOffset
//    (as powers) over any delay within half a sample it is taken, where kQuiet of the groups do not stand out. (Asked
//    for as much as the other kind there, a lag one sample wrong stayed so: read by the double the shared noise was
//    added and not taken off, and a recording that had 95 of 100 lines locked before had 41.)
//  - where the signal reaches some of the groups (those stand out) their phases slope as if by any delay: that has to be
//    kClearDelay times.
constexpr double kWhole = 0.25, kOffset = 1.08, kClearDelay = 1.5, kQuiet = 0.9;
// The delay is the paths' own, and lines them up (lag_by_noise), where it is such a whole number of samples, the groups are
// that quiet, and they are this coherent with it undone. MEASURED: on two weak flights all through 0.53 to 0.63, all of
// them, and 1.3 to 2.4 ns; where a strong signal's skirts are in the groups 0.1 to 0.3, a fifth of them, and any delay.
constexpr double kDelayKnown = 0.4;

// a * b. (std::complex's looks for a NaN in every product, by a call.)
inline cd mul(cd a, cd b) {
  return {a.real() * b.real() - a.imag() * b.imag(), a.real() * b.imag() + a.imag() * b.real()};
}
inline double square(double x) { return x * x; }
inline bool whole(double samples) { return std::fabs(samples - std::round(samples)) < kWhole; }
}  // namespace

void AntennaWeights::Sum::add(v4f x) {
  p += x * x;
  c += x * __builtin_shufflevector(x, x, 2, 3, 0, 1);
  d += x * __builtin_shufflevector(x, x, 3, 2, 1, 0);
}

AntennaWeights::Cov AntennaWeights::Sum::cov() const { return {p[0] + p[1], p[2] + p[3], cd(c[0] + c[1], d[1] - d[0])}; }

AntennaWeights::AntennaWeights(double fs, double carrier_hz) : _fs(fs / 1e6), _carrier(carrier_hz / 1e6) {
  for (int i = 0; i < kN; i++) {
    _window[i] = static_cast<float>(0.5 - 0.5 * std::cos(2 * M_PI * i / kN));
    int r = 0;
    for (int b = 1, k = i; b < kN; b <<= 1, k >>= 1) r = 2 * r + (k & 1);
    _order[i] = static_cast<uint8_t>(r);
  }
  for (int h = 1; h < kN; h <<= 1)
    for (int k = 0; k < h; k++) {
      const float c = static_cast<float>(std::cos(M_PI * k / h)), s = static_cast<float>(std::sin(M_PI * k / h));
      _turn_r[h - 1 + k] = all4(c), _turn_i[h - 1 + k] = v4f{s, -s, s, -s};
    }
  const double step = _fs / kN;  // MHz a bin
  for (int i = -kN / 2; i < kN / 2; i++)
    if (std::fabs(i * step - _carrier) <= kBandMhz && std::fabs(i * step) >= kDcMhz && std::abs(i) > 1)
      _band.push_back(static_cast<uint8_t>((i + kN) % kN));
  // the groups, from the lowest frequency up, one beside the other wherever there is room
  const bool wide = _fs > kWideFs;
  const double clear = wide ? kClearMhz : kClear20Mhz;
  const int size = std::max(1, static_cast<int>(std::lround(kGroupMhz / step * (wide ? 1 : 0.5))));
  for (int i = -kN / 2; i + size <= kN / 2 && _groups.size() < kMostGroups; i++) {
    const double lo = i * step, hi = (i + size - 1) * step;
    const bool noise_alone = (hi <= _carrier - clear || lo >= _carrier + clear) && (hi <= -kDcNoiseMhz || lo >= kDcNoiseMhz);
    if (!noise_alone || std::max(-lo, hi) > kEdge * _fs || lo < _carrier - kReachMhz || hi > _carrier + kReachMhz) continue;
    const int first = (i + kN) % kN;
    _groups.push_back({first, first + size, (lo + hi) / 2 - _carrier, {}, {}});
    i += size - 1;
  }
  for (int j = 0; j <= 2 * kDelays; j++)
    for (size_t i = 0; i < _groups.size(); i++) {
      const double turn = -2 * M_PI * (j - kDelays) * kDelayStepUs * _groups[i].mhz;
      _undo_r[j][i] = static_cast<float>(std::cos(turn)), _undo_i[j][i] = static_cast<float>(std::sin(turn));
    }
}

// The kPoints samples x as a spectrum into _x: both paths' at once, each in its two lanes.
void AntennaWeights::spectrum(const std::array<v4f, kPoints> &x) {
  for (int i = 0; i < kN; i++) _x[_order[i]] = x[i] * _window[i];
  for (int i = 0; i < kN; i += 4) {  // (the first two stages in one: they turn by nothing or by a quarter)
    const v4f a = _x[i] + _x[i + 1], b = _x[i] - _x[i + 1], c = _x[i + 2] + _x[i + 3], d = _x[i + 2] - _x[i + 3];
    const v4f e = __builtin_shufflevector(d, d, 1, 0, 3, 2) * v4f{1, -1, 1, -1};
    _x[i] = a + c, _x[i + 1] = b + e, _x[i + 2] = a - c, _x[i + 3] = b - e;
  }
  for (int h = 4; h < kN; h <<= 1)
    for (int i = 0; i < kN; i += 2 * h)
      for (int k = 0; k < h; k++) {
        const v4f u = _x[i + k], w = _x[i + k + h];
        const v4f v = w * _turn_r[h - 1 + k] + __builtin_shufflevector(w, w, 1, 0, 3, 2) * _turn_i[h - 1 + k];
        _x[i + k] = u + v, _x[i + k + h] = u - v;
      }
}

void AntennaWeights::next(const Look &x) {
  Sum band;
  for (const auto &stretch : x) {
    spectrum(stretch);
    for (const uint8_t k : _band) band.add(_x[k]);
    for (Group &g : _groups)
      for (int k = g.first; k < g.end; k++) g.now.add(_x[k]);
  }
  _signal.toward(band.cov(), _signal.aa + _signal.bb > 0 ? kFollow : 1);
  if (++_blocks % kLearnEvery == 0 || _blocks < kSettle) {
    learn_noise();
    noise_at_carrier();
  }
  solve(shared_that_counts());
}

// What the groups have gathered, into their averages. A look counts by its shape and not by its size: a change of the
// gain alone is nothing new.
void AntennaWeights::learn_noise() {
  if (_groups.empty()) return;
  const double looks = _blocks <= kSettle ? 1 : kLearnEvery, bins = _groups[0].end - _groups[0].first;  // (all are as wide)
  std::array<Cov, kMostGroups> now;
  double total = 0;
  for (size_t i = 0; i < _groups.size(); i++) {
    now[i] = _groups[i].now.cov();
    now[i].aa += kLeastNoise * bins * looks * kStretches, now[i].bb += kLeastNoise * bins * looks * kStretches;
    _groups[i].now = {};
    total += now[i].aa + now[i].bb;
  }
  const double counts = 1 / (1 + square(_over / kLoud));
  _learned = std::min(_learned * (1 - 1 / (kForget * kLong)) + counts, kLong);
  double rate = counts / _learned;
  if (_blocks >= kSettle && noise_changed(now, total)) {
    rate = kAnew;
    _learned = std::min(_learned, 2 / kAnew);
  }
  double mean = 0;
  for (size_t i = 0; i < _groups.size(); i++) {
    Cov &g = _groups[i].noise;
    now[i].aa /= total, now[i].bb /= total, now[i].ab /= total;
    g.toward(now[i], rate);
    mean += std::sqrt(g.aa * g.bb);
  }
  const double level = total * mean / (static_cast<double>(_groups.size()) * bins * looks) * static_cast<double>(_band.size());
  _level += (level - _level) * std::max(counts / _learned, kLevelLeast);
}

// Whether the groups' noise, all of it together, is another than the one learned: the most and the least of it there is
// through any weights, each against the learned noise through the same.
bool AntennaWeights::noise_changed(const std::array<Cov, kMostGroups> &now, double total) const {
  Cov n, known;
  for (size_t i = 0; i < _groups.size(); i++) n.add(now[i], 1 / total), known.add(_groups[i].noise, 1);
  if (known.det() <= 0) return false;
  const double middle = 0.5 * (n.aa * known.bb + n.bb * known.aa - 2 * mul(n.ab, std::conj(known.ab)).real()) / known.det();
  const double half = std::sqrt(std::max(square(middle) - n.det() / known.det(), 0.));
  return middle + half > kChanged * (middle - half);
}

// The delay with which the groups' coherences c, weighed by w, add up highest, in radians a MHz (*add_up: how high).
// quiet: none of them to speak of stands out.
double AntennaWeights::delay_of_noise(const std::array<cd, kMostGroups> &c, const std::array<double, kMostGroups> &w, bool quiet,
                                      double *add_up) const {
  static_assert(kMostGroups % 4 == 0);
  float cr[kMostGroups] = {}, ci[kMostGroups] = {};
  for (size_t i = 0; i < _groups.size(); i++)
    cr[i] = static_cast<float>(w[i] * c[i].real()), ci[i] = static_cast<float>(w[i] * c[i].imag());
  std::array<double, 2 * kDelays + 1> sum;
  for (int j = 0; j <= 2 * kDelays; j++) {
    v4f ar{}, ai{};
    for (size_t i = 0; i < _groups.size(); i += 4) {
      const v4f r = load4(cr + i), q = load4(ci + i), ur = load4(&_undo_r[j][i]), ui = load4(&_undo_i[j][i]);
      ar += r * ur - q * ui, ai += r * ui + q * ur;
    }
    sum[j] = square(ar[0] + ar[1] + ar[2] + ar[3]) + square(ai[0] + ai[1] + ai[2] + ai[3]);
  }
  // the highest of the steps from .. to, and where it is between them: the top of the parabola through three
  struct Top {
    double height, us;
  };
  const auto top = [&](int from, int to) {
    const auto j = std::max_element(sum.begin() + from, sum.begin() + to + 1) - sum.begin();
    double at = static_cast<double>(j) - kDelays;
    if (j > 0 && j < 2 * kDelays) {
      const double l = sum[j - 1], r = sum[j + 1], bend = l + r - 2 * sum[j];
      if (bend < 0) at += std::clamp(0.5 * (l - r) / bend, -0.5, 0.5);
    }
    return Top{sum[j], at * kDelayStepUs};
  };
  const int half = static_cast<int>(0.5 / _fs / kDelayStepUs);  // (half a sample)
  const Top near = top(kDelays - half, kDelays + half), any = top(0, 2 * kDelays);
  const Top best = any.height > (quiet && whole(any.us * _fs) ? kOffset : kClearDelay) * near.height ? any : near;
  *add_up = std::sqrt(best.height);
  return 2 * M_PI * best.us;
}

// The noise in the carrier's band, by the groups either side of it: a straight line through the (logarithm of the)
// paths' ratio, and one through their coherence, its delay undone.
void AntennaWeights::noise_at_carrier() {
  double least_a = 1e30, least_b = 1e30;
  for (const Group &g : _groups) least_a = std::min(least_a, g.noise.aa), least_b = std::min(least_b, g.noise.bb);
  if (_groups.empty()) return;
  std::array<cd, kMostGroups> c;
  std::array<double, kMostGroups> w;
  double sum = 0;
  for (size_t i = 0; i < _groups.size(); i++) {
    const Cov &n = _groups[i].noise;
    w[i] = 1 / (1 + square(square(std::max(n.aa / least_a, n.bb / least_b) / kStandsOut)));  // (over a half: it does not)
    c[i] = n.ab / std::sqrt(n.aa * n.bb);
    sum += w[i];
  }
  const auto level = std::count_if(w.data(), w.data() + _groups.size(), [](double x) { return x > 0.5; });
  const bool quiet = static_cast<double>(level) >= kQuiet * static_cast<double>(_groups.size());
  double add_up;
  _delay = delay_of_noise(c, w, quiet, &add_up);
  _delay_known = quiet && whole(_delay / (2 * M_PI) * _fs) && add_up > kDelayKnown * sum;
  double s1 = 0, s2 = 0, r0 = 0, r1 = 0;
  cd c0{}, c1{};
  for (size_t i = 0; i < _groups.size(); i++) {
    const Cov &n = _groups[i].noise;
    const double x = _groups[i].mhz / 10, r = std::log(n.aa / n.bb);
    const cd u = mul(c[i], std::polar(1., -_delay * _groups[i].mhz));
    s1 += w[i] * x, s2 += w[i] * x * x, r0 += w[i] * r, r1 += w[i] * x * r, c0 += w[i] * u, c1 += w[i] * x * u;
  }
  s2 += kLevelled * sum;
  const double det = sum * s2 - s1 * s1;
  _ratio = std::exp((s2 * r0 - s1 * r1) / det);
  _shared = kSafe / det * (s2 * c0 - s1 * c1);
  if (const double size = std::abs(_shared); size > kMostShared) _shared *= kMostShared / size;
}

// As much of the noise's shared part as the weights are to go by: less, the further the signal is over the noise
// already by plain weights, which do not know of it (each path by its amplitude over its noise, B in step with A).
AntennaWeights::cd AntennaWeights::shared_that_counts() const {
  if (!(_level > 0)) return _shared;
  const double r = std::sqrt(_ratio), aa = _signal.aa / r, bb = _signal.bb * r, ab = std::abs(_signal.ab);
  const double d = 0.5 * (aa - bb), g = std::sqrt(d * d + ab * ab);
  const double u2 = 0.5 + (g > 0 ? 0.5 * d / g : 0), v2 = std::max(0., 1 - u2), uv = std::sqrt(u2 * v2);
  const double along = ab > 0 ? mul(std::conj(_signal.ab), _shared).real() / ab : _shared.real();
  const double band = u2 * aa + v2 * bb + 2 * uv * ab, noise = 1 + 2 * uv * along;
  return _shared / (1 + square(band / (noise * _level) / kPlainDoes));
}

// The weights by the band's covariance T and the noise's, R = [[r, shared], [shared*, 1 / r]] with r^2 the paths' ratio:
// the principal eigenvector of L^-1 T L^-1* (L L* = R), brought back through L^-1.
void AntennaWeights::solve(cd shared) {
  const double r = std::sqrt(_ratio);
  const double i11 = 1 / std::sqrt(r), i22 = std::sqrt(r / (1 - std::norm(shared)));
  const cd i21 = -std::conj(shared) * (i22 / r);
  const Cov &t = _signal;
  const cd p = i21 * t.aa + i22 * std::conj(t.ab), q = mul(i21, t.ab) + i22 * t.bb;
  const double aa = i11 * i11 * t.aa, bb = mul(p, std::conj(i21)).real() + q.real() * i22;
  const cd ab = i11 * (t.aa * std::conj(i21) + i22 * t.ab);
  const double d = 0.5 * (aa - bb), middle = 0.5 * (aa + bb), half = std::sqrt(d * d + std::norm(ab));
  _over = half < middle ? (middle + half) / (middle - half) : 1e9;
  // (of its two forms the one that does not take two like numbers from each other)
  const cd u1 = d < 0 ? ab : cd(d + half), u2 = d < 0 ? cd(half - d) : std::conj(ab);
  const cd a = std::conj(u1) * i11 + mul(std::conj(u2), i21), b = std::conj(u2) * i22;
  const double size = std::abs(a) + std::abs(b);
  if (!(size > 0)) return;  // (silence: the weights stay)
  const cd o = mul(std::conj(a), cd(_w.a)) + mul(std::conj(b), cd(_w.b));
  const double along = std::abs(o);
  const cd turn = along > 1e-9 * size ? o / (along * size) : cd(1 / size);
  _w.a = cf(mul(a, turn)), _w.b = cf(mul(b, turn));
}

void AntennaWeights::delayed_by(int lag) {
  if (lag == _lag) return;
  const double turn = 2 * M_PI * (lag - _lag) / _fs;  // (radians a MHz)
  for (Group &g : _groups) g.noise.ab = mul(g.noise.ab, std::polar(1., turn * (g.mhz + _carrier)));
  _lag = lag;
}

std::optional<int> AntennaWeights::lag_by_noise() const {
  if (!_delay_known) return std::nullopt;
  return _lag - static_cast<int>(std::lround(_delay / (2 * M_PI) * _fs));
}

AntennaWeights::Reading AntennaWeights::reading() const {
  Reading s;
  const double r = std::sqrt(_ratio), na = _level * r, nb = _level / r;
  if (!(na > 0)) return s;
  const double wa = std::norm(_w.a), wb = std::norm(_w.b);
  const cd wab = mul(cd(_w.a), std::conj(cd(_w.b)));
  const auto through = [&](double aa, double bb, cd ab) { return wa * aa + wb * bb + 2 * mul(wab, ab).real(); };
  const double sa = std::max(_signal.aa - na, 0.), sb = std::max(_signal.bb - nb, 0.);
  const double out = through(_signal.aa, _signal.bb, _signal.ab) / through(na, nb, _shared * _level);
  // (over the whole of the stream there is as much more noise as it is wider than the band)
  const double wide = static_cast<double>(_band.size()) / kN;
  s.snr_a = wide * sa / na, s.snr_b = wide * sb / nb, s.snr = wide * std::max(out - 1, 0.);
  const double a = std::sqrt(wa * sa), b = std::sqrt(wb * sb);
  if (a + b > 0) s.b_share = b / (a + b);
  if (_signal.aa * _signal.bb > 0) s.coherence = std::abs(_signal.ab) / std::sqrt(_signal.aa * _signal.bb);
  return s;
}

}  // namespace kp
