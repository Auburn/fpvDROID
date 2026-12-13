// fpvDROID front end: the channel filter. See channel_filter.h.
#include "channel_filter.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "spectrum.h"
#include "sums.h"
#include "vec.h"

namespace kp {

ChannelFilter::ChannelFilter(double fs, bool always_in)
    : _fs(fs), _always_in(always_in), _hist_r(kHistory, 0.f), _hist_q(kHistory, 0.f), _fs_in(fs),
      _fft(std::make_unique<Fft>(kSpecN)), _win(hann(kSpecN)), _buf(kSpecN), _bins(kSpecN), _pow(kSpecN, 0.0) {}

ChannelFilter::~ChannelFilter() = default;

void ChannelFilter::steer(const Sync &s, double seconds) {
  Shape want = _want.load(std::memory_order_relaxed);
  const float width = want.width;
  if (s.snr <= 0) {
    // No lock, or no levels yet. The filter stays as it is, which a weak signal needs to be found again; but not
    // for long, in case it is the filter that is in the way.
    if (s.acquiring && width > 0 && (_lost += seconds) > kLostS) {
      want.width = 0;
      _want.store(want, std::memory_order_relaxed);
      _at_n = 0;
      _noise.reset();
    }
    return;
  }
  _lost = 0;
  // Where the middle of the signal's swing is: 1.75 sync depths above the tip, with the tip and the depth as the
  // decoder has them now. A weak signal's levels are not the transmitter's: they are pulled towards the middle of
  // whatever band reaches the discriminator, which is the filter's own middle once it is in, and the depth
  // shrinks by as much. Tip and depth as they are measured still lead there: each time the filter is put where
  // they say, it is that much nearer (by the part of the swing that is left), and it never runs past. (With a
  // depth from elsewhere under a shrunk tip it runs away: every step pulls the tip further.) Smoothed over
  // kSmoothS, so that levels that jump with the picture do not have the filter chasing them. (The levels are the
  // signal's the right way up; the filter sits in the stream, where an upside-down signal's middle is at minus
  // that. Put without the polarity it was on the wrong side of the carrier, by twice the middle's distance.)
  const float depth = s.blank - s.tip, at = s.sign * (s.tip + 1.75f * depth);
  const float sm = _at_n++ == 0 ? 1.f : static_cast<float>(std::min(1.0, seconds / kSmoothS));
  _at += sm * (at - _at);
  _now += sm * (depth - _now);
  // How wide: by the transmitter's sync depth, which is the deepest seen (a weak signal's only ever shrinks; the
  // smoothed one, or the noise in a weak signal's levels would make it deeper and deeper). And at least so wide that
  // it reaches the tip where the spectrum has it, the farthest lately too: its edge kTipRoomMhz beyond, where it
  // takes half a dB off. That only ever widens the filter. (Sized from the spectrum as from the levels, six depths of
  // 1.75 from the middle to the tip, it went 2 MHz wider than the levels on a signal that had been well as it was,
  // and the picture's noise 8 % up.)
  // A tip in the adapter's DC is left out of the spectrum, which then has the carrier ending short of the DC. Where it
  // does, on the tip's side, and the DC is no further from the filter's middle than a tip can be (kTipDepths of the
  // deepest sync, kDeepestMhz), the tip is taken to be at the DC. (Recorded: a VTX on R4 watched on B3 at 40 MS/s,
  // the chip at 5765 MHz, the tip 0.2 MHz under its DC: 7 MHz by the levels, the picture 56 pixels to the left.)
  const float decay = static_cast<float>(1 - seconds / 60);
  _depth = std::max({_depth * decay, _now, s.depth_ref});
  float reach = 0;
  if (const Span sp = span(); sp.found()) {
    float tip = s.sign > 0 ? sp.lo : sp.hi;
    const float dc = static_cast<float>(-_shift_mhz);  // (set before the threads begin, FrontEnd::set_shift)
    if ((_short_of_dc.load(std::memory_order_relaxed) & (s.sign > 0 ? 1 : 2)) && s.sign * (_at - dc) <= kTipDepths * kDeepestMhz)
      tip = dc;
    reach = std::max(0.f, s.sign * (_at - tip));
  }
  _tip_reach = std::max(_tip_reach * decay, reach);
  // In: by how much of the last tenth of a second or so the sync was noisy; out: by how much of the last second it
  // was clean (NoisyLatch; noisy: the filter is in).
  const bool noisy = _noise.update(s.snr, static_cast<float>(std::min(1.0, seconds / kJudgeS)),
                                   static_cast<float>(std::min(1.0, seconds / kLeaveS)));
  if (!noisy && !_always_in) {
    if (width > 0) {
      want.width = 0;
      _want.store(want, std::memory_order_relaxed);
    }
    return;
  }
  // (no depth worth the name seen yet: as wide as for the transmitter that swings widest, which costs the others
  // some of the gain and breaks no picture)
  const float w = std::max(_depth >= kMinDepth ? std::clamp(std::round(kDepths * _depth), kMinMhz, kMaxMhz) : kMaxMhz,
                           _tip_reach > 0 ? std::min(std::round(2 * (_tip_reach + kTipRoomMhz)), kMaxMhz) : 0.f);
  if (width <= 0 || std::fabs(w - width) >= 2) want.width = w;
  if (width <= 0 || std::fabs(_at - want.centre) > 0.5f) want.centre = std::round(_at * 4) / 4;
  _want.store(want, std::memory_order_relaxed);
}

void ChannelFilter::taps(float width, double fs, float h[kTaps]) {
  const double fc = 0.5e6 * width / fs;  // its edge, of the sample rate
  double sum = 0;
  for (int i = 0; i < kTaps; i++) {
    const double k = i - (kTaps - 1) / 2.0;
    const double win = 0.42 - 0.5 * std::cos(2 * M_PI * i / (kTaps - 1)) + 0.08 * std::cos(4 * M_PI * i / (kTaps - 1));
    h[i] = static_cast<float>((k == 0 ? 2 * fc : std::sin(2 * M_PI * fc * k) / (M_PI * k)) * win);
    sum += h[i];
  }
  for (int i = 0; i < kTaps; i++) h[i] = static_cast<float>(h[i] / sum);
}

bool ChannelFilter::retune() {
  const Shape want = _want.load(std::memory_order_relaxed);
  const float w = want.width, c = w > 0 ? want.centre : 0;
  if (w == _width && c == _centre) return false;
  _width = w;
  _centre = c;
  _changes.fetch_add(1, std::memory_order_relaxed);
  if (w > 0) taps(w, _fs, _h);
  _used.store({w, c}, std::memory_order_relaxed);
  // (the mixer moves with the middle, and the spectrum summed so far with it: it starts again; what it showed is in
  // the stream's frame, and stands)
  std::fill(_pow.begin(), _pow.end(), 0.0);
  _windows = 0;
  _fill = 0;
  return true;
}

void ChannelFilter::set_stream(double shift_hz, double fs_in) {
  _shift_mhz = shift_hz / 1e6;
  _fs_in = fs_in;
}

void ChannelFilter::look(const float *r, const float *q, int n) {
  for (int i = 0; i < n;) {
    if (_skip > 0) {
      const int s = std::min(_skip, n - i);
      _skip -= s;
      i += s;
      continue;
    }
    const int t = std::min(kSpecN - _fill, n - i);
    for (int j = 0; j < t; j++) _buf[static_cast<size_t>(_fill + j)] = {r[i + j], q[i + j]};
    _fill += t;
    i += t;
    if (_fill < kSpecN) continue;
    _fill = 0;
    _skip = kSpecEvery - kSpecN;
    _fft->run(_buf.data(), _win.data(), _bins.data());
    for (int k = 0; k < kSpecN; k++) _pow[static_cast<size_t>(k)] += std::norm(_bins[static_cast<size_t>(k)]);
    if (++_windows == kSpecWindows) read_span();
  }
}

void ChannelFilter::read_span() {
  // The bins, lowest first, each at its place in the stream's frame, but for the stream's own 0 Hz (the adapter's
  // DC: kDcNotchHz either side) and the band's outer fifth, of the stream as it came and as it is here.
  const double step = _fs / kSpecN / 1e6;
  _f.clear();
  _p.clear();
  for (int j = 0; j < kSpecN; j++) {
    const double fm = (j - kSpecN / 2) * step;     // the mixer's frame: the filter's middle at 0
    const double own = fm + _shift_mhz + _centre;  // the stream's own: its 0 Hz at 0
    if (std::fabs(own) <= kDcNotchHz / 1e6 || std::fabs(own) >= 0.4e-6 * _fs_in || std::fabs(fm) >= 0.4e-6 * _fs) continue;
    _f.push_back(static_cast<float>(fm + _centre));
    _p.push_back(static_cast<float>(_pow[static_cast<size_t>((j + kSpecN / 2) % kSpecN)]));
  }
  std::fill(_pow.begin(), _pow.end(), 0.0);
  _windows = 0;
  const int m = static_cast<int>(_p.size());
  Span sp;
  int short_of_dc = 0;  // the carrier ends short of the DC: bit 0 at its low end, bit 1 at its high end
  if (m >= 8) {
    // The noise: a low share of the bins (kSpecNoise), of all of them and of each side of the carrier's strongest
    // bin. Each side's own, where it is higher: the adapter's noise is not level across the band (at 40 MS/s it falls
    // by up to 2 dB towards the band's edge, which the carrier is 7 MHz from), and by the quiet side's the other
    // side's plain noise stood out as carrier all the way to the band's edge.
    const auto low_share = [&](int from, int to) {
      _sorted.assign(_p.begin() + from, _p.begin() + to);
      const auto at = _sorted.begin() + static_cast<long>(kSpecNoise * static_cast<double>(to - from));
      std::nth_element(_sorted.begin(), at, _sorted.end());
      return std::max(*at, 1e-30f);
    };
    // each bin a median of five
    _e.resize(static_cast<size_t>(m));
    for (int i = 0; i < m; i++) {
      float w[5];
      int c = 0;
      for (int k = std::max(0, i - 2); k <= std::min(m - 1, i + 2); k++) w[c++] = _p[static_cast<size_t>(k)];
      std::nth_element(w, w + c / 2, w + c);
      _e[static_cast<size_t>(i)] = w[c / 2];
    }
    const int b = static_cast<int>(std::max_element(_e.begin(), _e.end()) - _e.begin());
    const float noise = low_share(0, m), top = _e[static_cast<size_t>(b)] / noise - 1;
    if (top >= kSpecFound) {
      const float over = std::max(static_cast<float>(kSpecOver), static_cast<float>(kSpecRel) * top);
      // that way from the strongest bin, against that side's noise: the last bin over `over`, and then the strongest
      // within kSpecPeakMhz back in from it: the hump's top, where the carrier rests (its edge lies further out, the
      // more so the stronger the signal)
      const auto edge = [&](int d) {
        const float side = std::max(noise, d < 0 ? (b >= 8 ? low_share(0, b) : noise) : (m - b - 1 >= 8 ? low_share(b + 1, m) : noise));
        const auto over_noise = [&](int i) { return _e[static_cast<size_t>(i)] / side - 1; };
        int last = b;
        double gap = 0;
        for (int i = b + d; i >= 0 && i < m; i += d) {
          if (over_noise(i) >= over) last = i, gap = 0;
          else if ((gap += step) > kSpecGapMhz) break;
        }
        int peak = last;
        for (int i = last - d; (i - b) * d >= 0 && std::fabs(_f[static_cast<size_t>(i)] - _f[static_cast<size_t>(last)]) <= kSpecPeakMhz; i -= d)
          if (_e[static_cast<size_t>(i)] > _e[static_cast<size_t>(peak)]) peak = i;
        // (and whether it ended short of the adapter's DC that way: a tip in it is left out, and the carrier seems to
        // end short of it; steer() judges whether it could be there)
        const float dc = static_cast<float>(-_shift_mhz), half = static_cast<float>(kDcNotchHz / 1e6);
        if ((dc - _f[static_cast<size_t>(b)]) * d > 0 && d * ((dc - d * half) - _f[static_cast<size_t>(last)]) >= 0)
          short_of_dc |= d < 0 ? 1 : 2;
        return _f[static_cast<size_t>(peak)];
      };
      sp = Span{edge(-1), edge(+1)};
    }
  }
  _short_of_dc.store(short_of_dc, std::memory_order_relaxed);
  _span.store(sp, std::memory_order_relaxed);
}

ChannelFilter::Stream ChannelFilter::run(float *r, float *q, int n) {
  std::memcpy(r, _hist_r.data(), kHistory * sizeof(float));
  std::memcpy(q, _hist_q.data(), kHistory * sizeof(float));
  std::memcpy(_hist_r.data(), r + n, kHistory * sizeof(float));
  std::memcpy(_hist_q.data(), q + n, kHistory * sizeof(float));
  if (_width <= 0) return {r + kHistory / 2, q + kHistory / 2};
  fir(r, n, _fr);
  fir(q, n, _fq);
  return {_fr.data(), _fq.data()};
}

// One half of the stream (I or Q) through the filter: n samples out of the n + kHistory at s.
void ChannelFilter::fir(const float *s_in, int n, std::vector<float> &out_v) const {
  constexpr int Hc = kHistory, D = Hc / 2;
  out_v.resize(static_cast<size_t>(n));
  const float *__restrict s = s_in;
  float *__restrict out = out_v.data();
  // (the taps as locals: read from _h in the loop they are loaded again after every store to out, which for all
  // the compiler knows may have changed them: twelve loads more for every four outputs on arm64)
  float h[D + 1];
  for (int t = 0; t <= D; t++) h[t] = _h[t];
  // kGroups groups of four outputs a pass (vec.h), each output through the same arithmetic as one alone. A group's
  // windows are those of the group before it four places on, so most of what it reads another group of the pass
  // reads too and is loaded once: 31 loads for 12 outputs where group by group it is 69. A phone's core does
  // about one 128-bit load or operation a cycle (LG G7), so group by group half of this loop is loads: 36 cycles
  // for four outputs, 29 this way. (With four groups the compiler runs out of registers, and it is no faster.)
  // The middle tap's products come first, in a pass of their own, and the groups start from them as stored. A sum
  // that starts with two products leaves the compiler to pick which of them goes into the add whole (a fused
  // multiply-add on arm64), and with the middle tap's product made in the groups' loop it picked the other one
  // than it does for one output alone: other last bits, once in a few million samples.
  constexpr int kGroups = 3;
  const int whole = n - n % (4 * kGroups);  // what the groups take
  for (int i = 0; i < whole; i++) out[i] = h[D] * s[i + D];
  int j = 0;
  for (; j < whole; j += 4 * kGroups) {
    KP_SUMS_AS_WRITTEN
    v4f a[kGroups];
    for (int g = 0; g < kGroups; g++) a[g] = load4(out + j + 4 * g);
    for (int t = 0; t < D; t++)
      for (int g = 0; g < kGroups; g++)
        a[g] += h[t] * (load4(s + j + 4 * g + t) + load4(s + j + 4 * g + Hc - t));
    for (int g = 0; g < kGroups; g++) store4(out + j + 4 * g, a[g]);
  }
  for (; j < n; j++) {  // (what is left; the taps are the same from either end)
    float acc = h[D] * s[j + D];
    for (int t = 0; t < D; t++) acc += h[t] * (s[j + t] + s[j + Hc - t]);
    out[j] = acc;
  }
}

}  // namespace kp
