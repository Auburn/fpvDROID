#include "elrs.h"

#include <algorithm>
#include <cmath>
#include <map>

namespace kp {

namespace {
// ---------------------------------------------------------------------------------------- one slice (ElrsWatch)
// A bin is on when it stands kOverDb over its slice's floor: the median of the slice's bins in the span. Per slice, not
// over the capture: the chip's gain steps down while a strong packet is in the stream, and the whole band with it (seen
// on the recording: the floor 16 dB lower in some 0.1 ms than in others).
constexpr float kOverDb = 8;
// A run of on bins is a narrow signal where its bins within kWidthDb of its strongest are kMinHz..kMaxHz wide. LoRa at
// 812.5 kHz lights 4 to 6 bins of a slice (its chirps sweep the whole channel in each ~79 us symbol); Wi-Fi's 16.6 MHz
// is far wider, and noise lights a bin or two. Measured from its peak, not only from the floor: a packet 45 dB over the
// floor has skirts that reach past kMaxHz at kOverDb in some slices, and would come out in pieces.
constexpr double kMinHz = 0.45e6, kMaxHz = 1.5e6;
constexpr float kWidthDb = 10;
// The 2.4 GHz band's dip at the hardware centre is wider than the DC notch at 5 GHz (wifi-sdr FINDINGS.md, 2026-11-30:
// -5 dB at 0.5-1 MHz from it at 40 MS/s): the bins within this of the centre are left out.
constexpr double kDcSkipHz = 1.0e6;
// A run carries on a burst that is within kJoinMhz of it and was on one slice ago, or two (a slice lost to a strong
// burst of something else on top of it).
constexpr double kJoinMhz = 0.35;
constexpr double kJoinSlices = 2.5;
// A burst is kept that lasted kMinSlices or more and no longer than kMaxBurstUs: what stays on longer is a carrier (a
// VTX, a video link), no packet.
constexpr int kMinSlices = 2;
constexpr double kMaxBurstUs = 30e3;

// ---------------------------------------------------------------------------------------- the bursts (find_elrs)
// A link's packets are all as long as one another (its mode's time on the air: 3379 us, give or take nothing, at
// 250 Hz on the recording), while what else comes out as bursts is of any length (a packet cut in pieces where
// something on top of it took some slices, a packet at the hardware centre split by the DC skip). So the bursts are
// looked at by length: each length that kMinOfLength bursts or more share, within kLengthTol slices, the longest
// first.
constexpr int kMinOfLength = 6;
constexpr double kLengthTol = 1.5;
// A dwell: bursts within kJoinMhz of one another on one channel, each no more than kDwellGapUs after the one before.
// ELRS stays on a channel some 16 to 40 ms (4 packets at 250 Hz, 2 at 50 Hz) and comes back to it long after; a dwell
// that spans more than kSteadyUs is something that never hops (the 2448 MHz dongle of the recording) and says nothing
// about a link. Not much more than a link's longest: a sweep's step at 2.4 GHz looks 150 ms, and a dongle seen in it
// is a dwell of no more than that.
constexpr double kDwellGapUs = 45e3, kSteadyUs = 60e3;
// The period: the bursts of a dwell one after another are a whole number of periods apart (1 to kMaxMultiple: packets
// can be missed), within kPeriodTol of it, for kRegularShare of the intervals or more. Between kMinPeriodUs (1000 Hz)
// and kMaxPeriodUs (40 Hz).
constexpr int kMinIntervals = 4, kMaxMultiple = 4;
constexpr double kPeriodTol = 0.05, kRegularShare = 0.7;
constexpr double kMinPeriodUs = 0.9e3, kMaxPeriodUs = 25e3;
// ... and one of ELRS's packet rates at 2.4 GHz (its LoRa, FLRC and DVDA modes: D250 and D500 send at 250 and 500 Hz),
// within kRateTol. The dongle of the recording sends every 8 ms, 125 Hz, which is none.
constexpr double kRatesHz[] = {50, 100, 150, 250, 1000.0 / 3, 500, 1000};
constexpr double kRateTol = 0.03;
// A link hops: kMinChannels channels or more among its dwells of two bursts or more, kGridShare of them within
// kGridTolMhz of the ELRS grid. Bluetooth's grid (2402 + n MHz) lies 0.4 MHz from it.
constexpr int kMinDwells = 3, kMinChannels = 3;
constexpr double kGridTolMhz = 0.25, kGridShare = 0.7;

template <class T>
T median(std::vector<T> v) {
  if (v.empty()) return T{};
  std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
  return v[v.size() / 2];
}

// The intervals that are a whole number of periods p, within kPeriodTol (of one period), as a share of them all.
double regular_share(const std::vector<double> &d, double p) {
  int n = 0;
  for (double x : d) {
    const double k = std::round(x / p);
    if (k >= 1 && k <= kMaxMultiple && std::fabs(x - k * p) <= kPeriodTol * p) n++;
  }
  return d.empty() ? 0 : double(n) / double(d.size());
}

double grid_offset(double mhz) { return mhz - kElrsGridMhz - std::round(mhz - kElrsGridMhz); }
}  // namespace

// ---------------------------------------------------------------------------------------- ElrsWatch

ElrsWatch::ElrsWatch() : _fft(kN), _win(kN), _tmp(kN), _acc(kN, 0.f) {
  for (int i = 0; i < kN; i++) _win[i] = static_cast<float>(0.5 - 0.5 * std::cos(2 * M_PI * (i + 0.5) / kN));
}

void ElrsWatch::reset() {
  _open.clear();
  _bursts.clear();
  _carry.clear();
  std::fill(_acc.begin(), _acc.end(), 0.f);
  _frames = 0;
  _next_us = -1;
}

void ElrsWatch::add(const cf *x, size_t n, double fs, double centre_hz, double span_hz, double t_us) {
  const bool follows = fs == _fs && centre_hz == _centre && span_hz == _span && _next_us >= 0 &&
                       std::fabs(t_us - _next_us) < 0.5e6 / fs;
  if (!follows) {
    close_all();
    _carry.clear();
    std::fill(_acc.begin(), _acc.end(), 0.f);
    _frames = 0;
    _fs = fs;
    _centre = centre_hz;
    _span = span_hz;
    // where the next slice begins: the samples carried over belong to it
    _slice_t0 = t_us;
  }
  _next_us = t_us + n * 1e6 / fs;
  const double frame_us = kN * 1e6 / fs;
  auto frame = [&](const cf *p) {
    _fft.run(p, _win.data(), _tmp.data());
    for (int k = 0; k < kN; k++) _acc[k] += std::norm(_tmp[k]);
    if (++_frames == kSliceFrames) {
      slice(_slice_t0);
      _slice_t0 += kSliceFrames * frame_us;
      std::fill(_acc.begin(), _acc.end(), 0.f);
      _frames = 0;
    }
  };
  size_t i = 0;
  if (!_carry.empty()) {
    i = std::min(n, kN - _carry.size());
    _carry.insert(_carry.end(), x, x + i);
    if (_carry.size() < size_t(kN)) return;
    frame(_carry.data());
    _carry.clear();
  }
  for (; i + kN <= n; i += kN) frame(x + i);
  _carry.assign(x + i, x + n);
}

void ElrsWatch::slice(double t_us) {
  const double bin_hz = _fs / kN, slice_us = kSliceFrames * kN * 1e6 / _fs;
  // fftshifted: bin j is (j - kN / 2) * bin_hz from the centre; the FFT has it at (j + kN / 2) % kN
  float p[kN];
  bool in[kN];
  std::vector<float> span;
  for (int j = 0; j < kN; j++) {
    p[j] = _acc[(j + kN / 2) % kN];
    const double off = std::fabs((j - kN / 2) * bin_hz);
    in[j] = off <= _span && off > kDcSkipHz;
    if (in[j]) span.push_back(p[j]);
  }
  const float floor = median(span);
  if (!(floor > 0)) return;
  const float on = floor * std::pow(10.f, kOverDb / 10);
  // close what has not been on for too long, before this slice's runs are matched to the rest
  for (size_t o = 0; o < _open.size();) {
    if (t_us - _open[o].last_us > kJoinSlices * slice_us) {
      close(_open[o]);
      _open.erase(_open.begin() + o);
    } else {
      o++;
    }
  }
  for (int j = 0; j < kN;) {
    if (!in[j] || p[j] <= on) {
      j++;
      continue;
    }
    int e = j;
    double fsum = 0, wsum = 0;
    float peak = 0;
    for (; e < kN && in[e] && p[e] > on; e++) {
      fsum += p[e] * ((e - kN / 2) * bin_hz);
      wsum += p[e];
      peak = std::max(peak, p[e]);
    }
    // its width within kWidthDb of the peak: from the first such bin to the last
    const float tall = std::max(on, peak / std::pow(10.f, kWidthDb / 10));
    int a = j, z = e - 1;
    while (p[a] <= tall) a++;
    while (p[z] <= tall) z--;
    const double w = (z - a + 1) * bin_hz;
    j = e;
    if (w < kMinHz || w > kMaxHz) continue;
    const double mhz = (_centre + fsum / wsum) / 1e6;
    const float peak_db = 10 * std::log10(peak / floor);
    Open *best = nullptr;
    for (Open &o : _open)
      if (std::fabs(o.fsum / o.wsum - mhz) < kJoinMhz &&
          (!best || std::fabs(o.fsum / o.wsum - mhz) < std::fabs(best->fsum / best->wsum - mhz)))
        best = &o;
    if (best && best->last_us < t_us) {
      best->last_us = t_us;
      best->fsum += mhz * wsum;
      best->wsum += wsum;
      best->peak = std::max(best->peak, peak_db);
      best->slices++;
    } else if (!best) {
      _open.push_back(Open{t_us, t_us, mhz * wsum, wsum, peak_db, 1});
    }
  }
  // the bursts of the last kKeepUs
  const double keep = t_us - kKeepUs;
  size_t old = 0;
  while (old < _bursts.size() && _bursts[old].t_us < keep) old++;
  _bursts.erase(_bursts.begin(), _bursts.begin() + old);
}

void ElrsWatch::close(const Open &o) {
  const double slice_us = kSliceFrames * kN * 1e6 / _fs;
  const double dur = o.last_us + slice_us - o.t0_us;
  if (o.slices < kMinSlices || dur > kMaxBurstUs) return;
  ElrsBurst b{o.t0_us, dur, o.fsum / o.wsum, o.peak, int(std::lround(dur / slice_us))};
  // kept in the order they began
  auto at = std::upper_bound(_bursts.begin(), _bursts.end(), b.t_us,
                             [](double t, const ElrsBurst &x) { return t < x.t_us; });
  _bursts.insert(at, b);
}

void ElrsWatch::close_all() {
  for (const Open &o : _open) close(o);
  _open.clear();
}

std::optional<ElrsLink> ElrsWatch::link() const {
  std::optional<ElrsLink> l = find_elrs(_bursts);
  if (!l) return l;
  ElrsLink fresh = *l;
  fresh.seen_mhz.clear();
  fresh.seen_us.clear();
  for (size_t i = 0; i < l->seen_mhz.size(); i++)
    if (l->seen_us[i] >= _next_us - kFreshUs) {
      fresh.seen_mhz.push_back(l->seen_mhz[i]);
      fresh.seen_us.push_back(l->seen_us[i]);
    }
  if (fresh.seen_mhz.empty()) return std::nullopt;
  return fresh;
}

// ---------------------------------------------------------------------------------------- find_elrs

namespace {
struct Dwell {
  double mhz, last_us;
  std::vector<const ElrsBurst *> b;
  // on one channel for longer than a link stays there
  bool steady() const { return b.back()->t_us - b.front()->t_us > kSteadyUs; }
};

std::vector<Dwell> dwells_of(const std::vector<const ElrsBurst *> &bursts) {
  std::vector<Dwell> dwells;
  for (const ElrsBurst *b : bursts) {
    Dwell *d = nullptr;
    for (Dwell &x : dwells)
      if (std::fabs(x.mhz - b->mhz) < kJoinMhz && b->t_us - x.last_us <= kDwellGapUs) d = &x;
    if (!d) {
      dwells.push_back(Dwell{b->mhz, b->t_us, {}});
      d = &dwells.back();
    }
    d->b.push_back(b);
    d->last_us = b->t_us;
  }
  return dwells;
}

std::optional<ElrsLink> link_of(const std::vector<const ElrsBurst *> &bursts) {
  const std::vector<Dwell> dwells = dwells_of(bursts);
  // the dwells of two bursts or more, of something that hops
  std::vector<const Dwell *> used;
  std::vector<double> gaps;
  for (const Dwell &d : dwells) {
    if (d.b.size() < 2 || d.steady()) continue;
    used.push_back(&d);
    for (size_t i = 1; i < d.b.size(); i++) gaps.push_back(d.b[i]->t_us - d.b[i - 1]->t_us);
  }
  if (int(used.size()) < kMinDwells || int(gaps.size()) < kMinIntervals) return std::nullopt;
  // the period: the median interval, or half of it where that fits clearly more of them (every other packet missed)
  double p = median(gaps);
  if (regular_share(gaps, p / 2) > regular_share(gaps, p) + 0.15) p /= 2;
  if (regular_share(gaps, p) < kRegularShare) return std::nullopt;
  double sum = 0;
  int n = 0;
  for (double x : gaps) {
    const double k = std::round(x / p);
    if (k >= 1 && k <= kMaxMultiple && std::fabs(x - k * p) <= kPeriodTol * p) sum += x / k, n++;
  }
  p = sum / n;
  if (p < kMinPeriodUs || p > kMaxPeriodUs) return std::nullopt;
  if (std::none_of(std::begin(kRatesHz), std::end(kRatesHz),
                   [&](double r) { return std::fabs(1e6 / p - r) <= kRateTol * r; }))
    return std::nullopt;
  // it hops, on the grid
  std::vector<long> ch;  // every dwell's channel
  std::map<long, double> grid_ch;  // those on the grid, each with when its last burst began
  int on_grid = 0;
  std::vector<double> durs;
  std::vector<float> peaks;
  std::map<int, int> per_hop;
  for (const Dwell *d : used) {
    double fsum = 0;
    for (const ElrsBurst *b : d->b) {
      fsum += b->mhz;
      durs.push_back(b->dur_us);
      peaks.push_back(b->peak_db);
    }
    const double mhz = fsum / d->b.size();
    ch.push_back(std::lround(mhz - kElrsGridMhz));
    if (std::fabs(grid_offset(mhz)) <= kGridTolMhz) {
      on_grid++;
      double &last = grid_ch[ch.back()];
      last = std::max(last, d->b.back()->t_us);
    }
    per_hop[int(std::lround((d->b.back()->t_us - d->b.front()->t_us) / p)) + 1]++;
  }
  if (on_grid < kGridShare * used.size()) return std::nullopt;
  std::sort(ch.begin(), ch.end());
  ch.erase(std::unique(ch.begin(), ch.end()), ch.end());
  if (int(ch.size()) < kMinChannels) return std::nullopt;
  const double dur = median(durs);
  if (dur >= 0.95 * p) return std::nullopt;
  ElrsLink l;
  l.rate_hz = 1e6 / p;
  l.packet_us = dur;
  int best = 0;
  for (const auto &[k, c] : per_hop)
    if (c >= best) best = c, l.packets_per_hop = k;  // the commonest; of two as common, the longer
  l.channels = int(ch.size());
  l.lo_mhz = kElrsGridMhz + ch.front();
  l.hi_mhz = kElrsGridMhz + ch.back();
  l.peak_db = median(peaks);
  for (const auto &[c, t] : grid_ch) {
    l.seen_mhz.push_back(kElrsGridMhz + c);
    l.seen_us.push_back(t);
  }
  return l;
}
}  // namespace

std::optional<ElrsLink> find_elrs(const std::vector<ElrsBurst> &bursts) {
  // What never hops is told on all the bursts, before they are looked at by length: a dongle's bursts are not all of one
  // length either (one that sends 315 us reads 3 slices or 4, as it falls on them), and of one length alone it would be
  // short runs on one channel, as a link's dwells are.
  std::vector<const ElrsBurst *> all;
  for (const ElrsBurst &b : bursts) all.push_back(&b);
  std::vector<const ElrsBurst *> hopping;
  for (const Dwell &d : dwells_of(all))
    if (!d.steady()) hopping.insert(hopping.end(), d.b.begin(), d.b.end());
  std::sort(hopping.begin(), hopping.end(), [](const ElrsBurst *a, const ElrsBurst *b) { return a->t_us < b->t_us; });
  std::map<int, int> lengths;  // in slices, longest last
  for (const ElrsBurst *b : hopping) lengths[b->slices]++;
  for (auto it = lengths.rbegin(); it != lengths.rend(); ++it) {
    std::vector<const ElrsBurst *> like;
    for (const ElrsBurst *b : hopping)
      if (std::abs(b->slices - it->first) <= kLengthTol) like.push_back(b);
    if (int(like.size()) < kMinOfLength) continue;
    if (auto l = link_of(like)) return l;
  }
  return std::nullopt;
}

}  // namespace kp
