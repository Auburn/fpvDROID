// fpvDROID front end: a weak signal's carrier followed ahead of the discriminator. See carrier_track.h.
#include "carrier_track.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <type_traits>

#include "turns.h"

namespace kp {

namespace {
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

template <class N>
CarrierTrack<N>::CarrierTrack(double fs)
    : _fs(fs), _strength(fs, kTrackDelay), _zr(kMost + kOver), _zq(kMost + kOver), _steps(kMost + kOver),
      _fr(kMost + kOver), _fq(kMost + kOver) {
  for (int k = 0; k < kFilters; k++) {
    const float db = static_cast<float>(kFromDb + k) + 0.5f, open = ramp(db, kOpenDb, kOpenAllDb);
    const float colour = std::max(kLeastColour + (1 - kLeastColour) * ramp(db, kColourDb[0], kColourDb[1]), open);
    std::vector<float> h(kFirTaps, 0.f);
    add_lowpass(h, 0.7 + 0.5 * ramp(db, 0, 6), 1 - open, fs);
    add_lowpass(h, 2.8, open - colour, fs);
    add_lowpass(h, 4.5 + 2.5 * ramp(db, 8, 12), colour, fs);
    _bank.push_back(std::move(h));
  }
}

// n samples from y on, each turned back by all the steps up to its own, into (zr, zq). (Four vectors side by side, as the
// discriminator has them.)
template <class N>
void CarrierTrack<N>::turn_back(IqAt<T> y, int n, const typename N::Whole *steps, T *zr, T *zq) {
  using V = typename N::V;
  using W = typename Turns<N>::W;
  using S = typename Turns<N>::S;
  constexpr int kN = N::kN, kSide = 4, kPass = kSide * kN;
  static_assert(kPass <= kOver);
  typename N::Whole ends[kPass];  // the last pass's turns
  N::run([=, from = _phase, end = ends]() KP_LANE_FN {
    const V s1 = N::all(1.570796f), s3 = N::all(-0.64357f), s5 = N::all(0.072775f);
    const V one = N::all(1), c2 = N::all(-1.22556f), c4 = N::all(0.225564f);
    const W half = W{} + Angle<N>::kSign, quarter = half / 2;
    W at = W{} + from;
    for (int i = 0; i < n; i += kPass) {
      W p[kSide], size[kSide];
      V y1[kSide], s[kSide], c[kSide];
      std::memcpy(p, steps + i, sizeof p);
      for (int v = 0; v < kSide; v++) p[v] = Turns<N>::running(p[v], at), at = Turns<N>::last(p[v]);
      // each turn's sine and cosine: folded to a quarter either side, two short polynomials (to 1e-3), and their signs
      for (int v = 0; v < kSide; v++) {
        size[v] = reinterpret_cast<S>(p[v]) < 0 ? -p[v] : p[v];
        const W rest = half - size[v];
        y1[v] = Turns<N>::quarters(size[v] < rest ? size[v] : rest);
      }
      for (int v = 0; v < kSide; v++) {
        const V y2 = y1[v] * y1[v];
        s[v] = Angle<N>::signed_as(y1[v] * (s1 + y2 * (s3 + y2 * s5)), reinterpret_cast<V>(p[v]));
        c[v] = Angle<N>::signed_as(one + y2 * (c2 + y2 * c4), reinterpret_cast<V>(quarter - size[v]));
      }
      for (int v = 0; v < kSide; v++) {
        const V r = N::load(y.r + i + kN * v), q = N::load(y.q + i + kN * v);
        N::store(zr + i + kN * v, r * c[v] + q * s[v]);
        N::store(zq + i + kN * v, q * c[v] - r * s[v]);
      }
      if (i + kPass >= n) std::memcpy(end, p, sizeof p);
    }
  });
  _phase = ends[(n - 1) % kPass];
}

// From here on it is followed: until now the stream was as it came, turned back by nothing.
template <class N> void CarrierTrack<N>::begin(IqAt<T> y) {
  _following = true;
  _phase = 0;
  _strength.begin();
  _lines.begin();
  constexpr int kSeen = EvenFir<N>::kFront + N::kN;  // (what the narrower filter reads)
  static_assert(kSeen + CarrierLines::kAhead <= kKept);
  std::copy_n(y.r - CarrierLines::kAhead - kSeen, kSeen, _zr.anew() - kSeen);
  std::copy_n(y.q - CarrierLines::kAhead - kSeen, kSeen, _zq.anew() - kSeen);
  std::fill_n(_steps.anew() - kKept, kKept, typename N::Whole{0});
}

template <class N>
void CarrierTrack<N>::demod(IqAt<T> y, IqAt<T> x, int n, double period, const float taps[kFirTaps], float centre,
                            float *out) {
  constexpr int kN = N::kN;
  if (!_following) begin(y);
  _strength.measure<N>(y, x, n, taps);
  typename N::Whole *steps = _steps.next(n);
  T *zr = _zr.next(n), *zq = _zq.next(n);
  _lines.take<N>(y, n, period, _strength, steps);
  turn_back(y.back(CarrierLines::kAhead), n, steps, zr, zq);
  const float k = static_cast<float>(_fs / (2 * M_PI) / 1e6);
  if (_strength.none()) {
    const IqAt<T> late = y.back(kTrackDelay);
    return discriminate<N>(late.r, late.q, n, k, [=](int) KP_LANE_FN { return all4(centre); }, out);
  }
  _narrow.set(_bank[static_cast<size_t>(std::clamp(_strength.db() - kFromDb, 0.f, kFilters - 1.f))].data());
  // (a vector more, ahead of the chunk's: the discriminator wants the sample before, given out as these are now)
  _narrow.run(zr - kN, n + kN, _fr.data());
  _narrow.run(zq - kN, n + kN, _fq.data());
  // what was taken off goes back on, each step to where the filter has put its sample
  typedef std::make_signed_t<typename N::Whole> Four __attribute__((vector_size(4 * sizeof(typename N::Whole))));
  const typename N::Whole *back = steps - kFirHistory / 2;
  const float mhz = static_cast<float>(_fs / 1e6 / Turns<N>::kTurn);
  discriminate<N>(_fr.data() + kN, _fq.data() + kN, n, k, [=](int i) KP_LANE_FN {
    Four by;
    std::memcpy(&by, back + i, sizeof by);
    return __builtin_convertvector(by, v4f) * all4(mhz) + all4(centre);
  }, out);
}

template class CarrierTrack<Lanes32>;
#if defined(__aarch64__)
template class CarrierTrack<Lanes16>;
#endif

}  // namespace kp
