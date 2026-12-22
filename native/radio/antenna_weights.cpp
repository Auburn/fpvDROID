// The two antennas' weights where part of their noise is shared: see antenna_weights.h.
#include "antenna_weights.h"

#include <algorithm>
#include <cmath>

namespace kp {

namespace {
using cd = AntennaWeights::cd;
constexpr int kN = static_cast<int>(AntennaWeights::kPoints);

// The carrier's band: so far either side of it (a sync tip lies 2.7 MHz under it, white as far over), without the
// bins about the stream's 0 Hz, where the adapter's DC is.
constexpr double kBandMhz = 5, kDcMhz = 0.75;
// The noise's groups: this wide (half of it at 20 MS/s, where there is little room), so far from the carrier or more (at
// 20 MS/s less, or a stream tuned beside its carrier has them all on one side of it) and no further, and clear of the
// DC and of the stream's edges (a share of its rate).
constexpr double kGroupMhz = 1.25, kClearMhz = 7, kClear20Mhz = 6, kReachMhz = 17, kDcNoiseMhz = 1.75, kEdge = 0.46;
constexpr double kWideFs = 30;  // (MS/s: the rates over this are the 40)

// The band's average: ~5 blocks (130 us at 40 MS/s).
constexpr double kFollow = 0.2;
// The noise's: every kLearnEvery blocks (a bank; at first every block), over kLong of those (25 ms at 40 MS/s). A look
// with the signal kStrong times over the noise counts half, a stronger one less: its skirts are in the groups. What is
// learned is forgotten over kForget times that long all the same: read against a wrong noise, anything looks strong.
constexpr size_t kLearnEvery = 8, kSettle = 4 * kLearnEvery;
constexpr double kLong = 125, kStrong = 100, kForget = 4;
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
constexpr double kStrongEnough = 100;
// A delay of more than half a sample is taken only where it makes the groups' coherences add up to this many times what
// they do within that (as powers): where a signal reaches some of the groups their phases slope as if by a delay.
constexpr double kClearDelay = 1.5;
// That delay is the paths' own where the groups are this coherent with it undone (at 20 MS/s, where they lie closer
// together, more so), this many of them do not stand out, and it is no further than this from a whole number of samples:
// seen on either side of the carrier alone, an offset has a fainter double 40 to 70 ns off, and that is not. MEASURED: on
// two weak flights all through 0.53 to 0.63, all of them, and 1.3 to 2.4 ns; where a strong signal's skirts are in the
// groups 0.1 to 0.3, a fifth of them, and any delay.
constexpr double kDelayKnown = 0.4, kDelayKnown20 = 0.8, kQuiet = 0.9, kWhole = 0.2;

// a * b. (std::complex's looks for a NaN in every product, by a call.)
inline cd mul(cd a, cd b) {
  return {a.real() * b.real() - a.imag() * b.imag(), a.real() * b.imag() + a.imag() * b.real()};
}
inline double square(double x) { return x * x; }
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
    if (std::fabs(i * step - _carrier) <= kBandMhz && std::fabs(i * step) >= kDcMhz)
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

AntennaWeights::Pair AntennaWeights::next(const Look &x) {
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
  return _w;
}

// What the groups have gathered, into their averages. A look counts by its shape and not by its size: a change of the
// gain alone is nothing new.
void AntennaWeights::learn_noise() {
  if (_groups.empty()) return;
  const double looks = _blocks < kSettle ? 1 : kLearnEvery, bins = _groups[0].end - _groups[0].first;  // (all are as wide)
  std::array<Cov, kMostGroups> now;
  double total = 0;
  for (size_t i = 0; i < _groups.size(); i++) {
    now[i] = _groups[i].now.cov();
    now[i].aa += kLeastNoise * bins * looks * kStretches, now[i].bb += kLeastNoise * bins * looks * kStretches;
    _groups[i].now = {};
    total += now[i].aa + now[i].bb;
  }
  const double counts = 1 / (1 + square(_over / kStrong));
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
  _level += (level - _level) * std::max(counts / _learned, 0.05);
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
double AntennaWeights::delay_of_noise(const std::array<cd, kMostGroups> &c, const std::array<double, kMostGroups> &w,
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
  const int half = static_cast<int>(0.5 / _fs / kDelayStepUs);  // (half a sample)
  const auto top = [&](int from, int to) { return std::max_element(sum.begin() + from, sum.begin() + to + 1) - sum.begin(); };
  const auto near = top(kDelays - half, kDelays + half), any = top(0, 2 * kDelays);
  const auto best = sum[any] > kClearDelay * sum[near] ? any : near;
  double at = static_cast<double>(best) - kDelays;
  if (best > 0 && best < 2 * kDelays) {  // (between two steps: the top of the parabola through three)
    const double l = sum[best - 1], r = sum[best + 1], bend = l + r - 2 * sum[best];
    if (bend < 0) at += std::clamp(0.5 * (l - r) / bend, -0.5, 0.5);
  }
  *add_up = std::sqrt(sum[best]);
  return 2 * M_PI * kDelayStepUs * at;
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
  double add_up;
  _delay = delay_of_noise(c, w, &add_up);
  const double m = static_cast<double>(_groups.size()), samples = _delay / (2 * M_PI) * _fs;
  const auto quiet = std::count_if(w.data(), w.data() + _groups.size(), [](double x) { return x > 0.5; });
  _delay_known = add_up > (_fs > kWideFs ? kDelayKnown : kDelayKnown20) * sum && static_cast<double>(quiet) >= kQuiet * m &&
                 std::fabs(samples - std::round(samples)) < kWhole;
  // (the paths once lined up by a measured offset, no more than half a sample can be left)
  const double most = _lag_measured ? M_PI / _fs : 1e9, delay = std::clamp(_delay, -most, most);
  double s1 = 0, s2 = 0, r0 = 0, r1 = 0;
  cd c0{}, c1{};
  for (size_t i = 0; i < _groups.size(); i++) {
    const Cov &n = _groups[i].noise;
    const double x = _groups[i].mhz / 10, r = std::log(n.aa / n.bb);
    const cd u = mul(c[i], std::polar(1., -delay * _groups[i].mhz));
    s1 += w[i] * x, s2 += w[i] * x * x, r0 += w[i] * r, r1 += w[i] * x * r, c0 += w[i] * u, c1 += w[i] * x * u;
  }
  s2 += 0.05 * sum;  // (from one side alone the slope is a guess: kept small)
  const double det = sum * s2 - s1 * s1;
  _ratio = std::exp((s2 * r0 - s1 * r1) / det);
  _shared = (s2 * c0 - s1 * c1) / det;
  // over the whole of the band the shared part is out of step by its delay
  const double off = delay * kBandMhz;
  _shared *= kSafe * (std::fabs(off) > 1e-3 ? std::sin(off) / off : 1);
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
  return _shared / (1 + square(band / (noise * _level) / kStrongEnough));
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

void AntennaWeights::delayed_by(int lag, bool measured) {
  _lag_measured = measured;
  if (lag == _lag) return;
  // what is known of the phases between the paths turns with it
  const double turn = 2 * M_PI * (lag - _lag) / _fs;  // (radians a MHz)
  for (Group &g : _groups) g.noise.ab = mul(g.noise.ab, std::polar(1., turn * (g.mhz + _carrier)));
  _signal.ab = mul(_signal.ab, std::polar(1., turn * _carrier));
  _w.b *= cf(std::polar(1., turn * _carrier));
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
