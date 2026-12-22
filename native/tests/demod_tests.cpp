// kp_demod_tests: the front end's demod() half by itself (video.h, demod.cpp) and its channel filter
// (channel_filter.h), on carriers made here: what the discriminator reads at 20 MS/s and at 40 MS/s (through the
// halfband), and that a stream comes out the same however it is cut into calls (ctest: "demod"). Plain checks, as
// in radio_tests.cpp. KP_TEST_VERBOSE: every case's numbers. On an arm64 core with 16-bit float arithmetic
// (half::cpu_has_fp16) each test runs twice, in 32-bit and in 16-bit floats, and the two are held against each other;
// elsewhere in 32-bit only (a PC: run the arm64 build under qemu-aarch64 for the 16-bit half, docs/development.md).
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <vector>

#include "channel_filter.h"
#include "half.h"
#include "video.h"

using namespace kp;

static int g_checks = 0, g_failed = 0;
static bool g_half = false;  // the tests' round in 16-bit floats (DecoderOpts::half_floats; channel filters' `half`)
#define CHECK(c)                                                                                       \
  do {                                                                                                 \
    g_checks++;                                                                                        \
    if (!(c)) {                                                                                        \
      g_failed++;                                                                                      \
      std::fprintf(stderr, "%s:%d: CHECK failed%s: %s\n", __FILE__, __LINE__, g_half ? " (16-bit)" : "", #c); \
    }                                                                                                  \
  } while (0)

// A case's numbers are printed when it failed, or for all cases with KP_TEST_VERBOSE set.
static bool shown(bool ok) { return !ok || std::getenv("KP_TEST_VERBOSE"); }

// Numbers spread evenly over [0, 1), the same from run to run (xorshift).
struct Random {
  uint64_t x;
  double uniform() {
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    return static_cast<double>(x >> 11) * (1.0 / 9007199254740992.0);
  }
};

// ---------------------------------------------------------------------------------------- the signal
constexpr double kSize = 1000;  // the carrier's size, as a strong signal's samples are

// n samples of an FM carrier at the rate fs: at sample i it is centre + mhz(i) MHz above the stream's centre. On
// top of `own`, the stream's own offset (the adapter's DC line).
static std::vector<cf> carrier(double fs, size_t n, double centre, const std::function<double(size_t)> &mhz, cf own = {}) {
  std::vector<cf> x(n);
  double ph = 0;
  for (size_t i = 0; i < n; i++) {
    ph = std::remainder(ph + 2 * M_PI * (centre + mhz(i)) * 1e6 / fs, 2 * M_PI);
    x[i] = own + cf(static_cast<float>(kSize * std::cos(ph)), static_cast<float>(kSize * std::sin(ph)));
  }
  return x;
}

// A second carrier on top, one that stands still: `size` of the first one's, mhz above the stream's centre.
static void add_carrier(std::vector<cf> &x, double fs, double mhz, double size) {
  for (size_t i = 0; i < x.size(); i++) {
    const double ph = std::remainder(2 * M_PI * mhz * 1e6 / fs * static_cast<double>(i), 2 * M_PI);
    x[i] += cf(static_cast<float>(size * kSize * std::cos(ph)), static_cast<float>(size * kSize * std::sin(ph)));
  }
}

// The stream through demod(), in calls of the lengths that next() gives (the last one cut to what is left).
static std::vector<float> demod(FrontEnd &fe, const std::vector<cf> &x, const std::function<size_t()> &next) {
  std::vector<float> all;
  Demodulated d;
  for (size_t at = 0; at < x.size();) {
    const size_t n = std::min(next(), x.size() - at);
    fe.demod(x.data() + at, n, d);
    all.insert(all.end(), d.d.begin(), d.d.end());
    at += n;
  }
  return all;
}

// A front end for demod() alone: no pictures wanted, and no channel filter unless asked for (with one the stream
// comes 34 samples later, filter in or out: by half its length and by what follows a weak signal's carrier behind it).
static FrontEnd front_end(double fs, double centre_mhz, bool with_filter = false, bool in16 = g_half) {
  DecoderOpts o;
  o.channel_filter = with_filter;
  o.half_floats = in16;
  return FrontEnd(fs, centre_mhz * 1e6, [](const Frame &) {}, o);
}

// The largest |a - b| from sample `from` on (a and b as long as each other).
static double apart(const std::vector<float> &a, const std::vector<float> &b, size_t from) {
  double worst = 0;
  for (size_t i = from; i < std::min(a.size(), b.size()); i++) worst = std::max(worst, std::fabs(double(a[i]) - b[i]));
  return worst;
}

// ---------------------------------------------------------------------------------------- the tests

// A carrier that stands still comes out as its distance from where the front end is tuned, in MHz: one output a
// sample at 20 MS/s, one for every two at 40 MS/s. With the stream's own offset in it too, once the front end has
// followed that (it takes a third of what is left with every 4096 samples).
static void a_carrier_reads_its_distance() {
  for (const double fs : {20e6, 40e6}) {
    const double tuned = fs / 4e6;  // 5 MHz above the stream's centre at 20 MS/s, 10 at 40
    for (const double f0 : {-3.0, -0.5, 0.0, 1.25, 3.0}) {
      const size_t n = 40 * 8192;
      const auto x = carrier(fs, n, tuned + f0, [](size_t) { return 0.0; }, cf(40, -25));
      FrontEnd fe = front_end(fs, tuned);
      const auto d = demod(fe, x, [] { return size_t(8192); });
      const size_t want = fs >= 40e6 ? n / 2 : n, settled = want * 3 / 4;
      double worst = 0;
      for (size_t i = settled; i < d.size(); i++) worst = std::max(worst, std::fabs(d[i] - f0));
      const bool ok = d.size() == want && worst < 0.005;
      CHECK(ok);
      if (shown(ok))
        std::printf("%2.0f MS/s, carrier %+5.2f MHz from the tuning: %zu outputs (%zu wanted), off by %.5f MHz at the most\n",
                    fs / 1e6, f0, d.size(), want, worst);
    }
  }
}

// A carrier that moves is followed: the output is where the carrier was, as late as the halfband makes it (its 23
// taps: 11 samples of the stream, and the discriminator's half step). And at 40 MS/s what is outside the halfband's
// band does not come through: with a second carrier a third the size 15 MHz above the tuning, the output is
// within 0.02 MHz of where the first one was (unfiltered, the halving would fold the second onto the first, and
// the output would be a MHz off).
static void a_moving_carrier_is_followed() {
  for (const double fs : {20e6, 40e6}) {
    for (const bool second : {false, true}) {
      if (second && fs < 40e6) continue;
      const double tuned = fs / 4e6;
      const auto f = [fs](double i) { return 2.0 * std::sin(2 * M_PI * 15.7e3 * i / fs); };
      auto x = carrier(fs, 24 * 8192, tuned, [&](size_t i) { return f(static_cast<double>(i)); });
      if (second) add_carrier(x, fs, tuned + 15, 0.33);
      FrontEnd fe = front_end(fs, tuned);
      const auto d = demod(fe, x, [] { return size_t(8192); });
      double worst = 0;
      for (size_t j = 100; j < d.size(); j++) {
        // (the carrier's frequency at sample i is what turns it from sample i - 1 to i: output j is that turn for
        // i = j at 20 MS/s, and at 40 MS/s the mean of the two turns about 2 j - 11.5)
        const double at = fs >= 40e6 ? 2.0 * j - 11.5 : static_cast<double>(j);
        worst = std::max(worst, std::fabs(d[j] - f(at)));
      }
      const bool ok = worst < (second ? 0.02 : 0.01);
      CHECK(ok);
      if (shown(ok))
        std::printf("%2.0f MS/s, a carrier swinging 2 MHz either way%s: off by %.5f MHz at the most\n", fs / 1e6,
                    second ? ", another 15 MHz above the tuning" : "", worst);
    }
  }
}

// The stream cut into calls of other lengths: as many outputs as cut into whole banks, and the same ones. Bit for
// bit where the cuts fall on whole chunks of 4096 (the front end then does the very same work). Elsewhere within
// 0.01 MHz: the stream's own offset is taken as each chunk's mean, so other cuts make it a little different (a
// thousandth of the carrier at the most), and nothing else may differ: a sample in the wrong place is a MHz. Odd
// lengths have chunks begin at the halfband's odd places and end without the odd one. At 40 MS/s with the second
// carrier outside the halfband's band, as above: a tap on the wrong sample lets some of it through.
// (No cut here leaves a chunk of a few samples: such a chunk's mean is no offset but the carrier itself, and the
// samples after it are the worse for it. The radio's calls are whole banks.)
static void the_stream_cut_anywhere() {
  for (const double fs : {20e6, 40e6}) {
    for (const bool with_filter : {false, true}) {
      const double tuned = fs / 4e6;
      const size_t n = 60 * 8192 + 1234;
      auto x = carrier(fs, n, tuned, [fs](size_t i) {
        return 2.0 * std::sin(2 * M_PI * 15.7e3 * i / fs) + 0.3 * std::sin(2 * M_PI * 1.1e6 * i / fs);
      });
      if (fs >= 40e6) add_carrier(x, fs, tuned + 15, 0.33);
      const auto run = [&](const std::function<size_t()> &next) {
        FrontEnd fe = front_end(fs, tuned, with_filter);
        return demod(fe, x, next);
      };
      const auto banks = run([] { return size_t(8192); });
      const size_t want = fs >= 40e6 ? n / 2 : n;
      CHECK(banks.size() == want);
      struct Cut {
        const char *name;
        bool whole;  // the cuts fall on whole chunks
        std::function<size_t()> next;
      };
      Random rng{0x9e3779b97f4a7c15ull};
      size_t k = 0;
      const Cut cuts[] = {
          {"65536", true, [] { return size_t(65536); }},
          {"4096", true, [] { return size_t(4096); }},
          {"2049", false, [] { return size_t(2049); }},
          {"8191", false, [] { return size_t(8191); }},
          {"12287", false, [] { return size_t(12287); }},
          {"4095 and 2049 by turns", false, [&k] { return size_t(k++ % 2 ? 2049 : 4095); }},
          {"2001 to 4096", false, [&rng] { return size_t(2001 + rng.uniform() * 2096); }},
      };
      for (const Cut &c : cuts) {
        const auto d = run(c.next);
        const double off = apart(banks, d, 0);
        const bool ok = d.size() == want && (c.whole ? d == banks : off < 0.01);
        CHECK(ok);
        if (shown(ok))
          std::printf("%2.0f MS/s%s, calls of %s: %zu outputs (%zu wanted), %.6f MHz from whole banks' at the most\n",
                      fs / 1e6, with_filter ? " (channel filter there, out)" : "", c.name, d.size(), want, off);
      }
    }
  }
}

// The channel filter by itself, in: what is inside its width goes through whole, what is well outside does not, and
// a stream cut into chunks of any length comes out as it does in whole ones (to a few parts in a million: the
// same sums, but the compiler may take a chunk's last samples in another order than the rest). At its narrowest
// and at its widest.
static void the_channel_filter_cut_anywhere() {
  constexpr int P = ChannelFilter::kHistory;
  constexpr double fs = 20e6;
  for (const float depth : {1.2f, 2.2f}) {  // sync depths that ask for 7 and for 13 MHz
    // a stream of three tones: 1 MHz (inside), 9 MHz (outside), and one at the stream's centre in Q alone
    const size_t n = 50000;
    std::vector<float> r(n), q(n);
    for (size_t i = 0; i < n; i++) {
      r[i] = static_cast<float>(600 * std::cos(2 * M_PI * 1e6 * i / fs) + 300 * std::cos(2 * M_PI * 9e6 * i / fs));
      q[i] = static_cast<float>(600 * std::sin(2 * M_PI * 1e6 * i / fs) + 150);
    }
    float width = 0;
    const auto run = [&](const std::function<size_t()> &next) {
      ChannelFilter f(fs, fs, 0, true, g_half);
      const ChannelFilter::Sync s{false, 10.f, -4.f, -4.f + depth, depth, 1.f};
      for (int k = 0; k < 20; k++) f.steer(s, 0.1);
      f.retune();
      width = f.in_use().width;
      std::vector<float> out_r, out_q, cr, cq;
      for (size_t at = 0; at < n;) {
        const size_t m = std::min(next(), n - at);
        cr.assign(m + P, 0.f);
        cq.assign(m + P, 0.f);
        std::copy(r.begin() + at, r.begin() + at + m, cr.begin() + P);
        std::copy(q.begin() + at, q.begin() + at + m, cq.begin() + P);
        const ChannelFilter::Stream o = f.run(cr.data(), cq.data(), static_cast<int>(m));
        out_r.insert(out_r.end(), o.r, o.r + m);
        out_q.insert(out_q.end(), o.q, o.q + m);
        at += m;
      }
      return std::pair(out_r, out_q);
    };
    const auto whole = run([] { return size_t(2048); });
    // what comes out: the 1 MHz tone at its size, 11 samples late (the filter's 23 taps), the 9 MHz one all but
    // gone, Q's own level as it was
    double worst = 0;
    for (size_t i = 100; i < n; i++) {
      const double t = static_cast<double>(i) - P / 2;
      worst = std::max(worst, std::fabs(whole.first[i] - 600 * std::cos(2 * M_PI * 1e6 * t / fs)));
      worst = std::max(worst, std::fabs(whole.second[i] - (600 * std::sin(2 * M_PI * 1e6 * t / fs) + 150)));
    }
    const bool filtered = width == (depth < 2 ? 7.f : 13.f) && worst < 0.01 * 600;
    CHECK(filtered);
    if (shown(filtered)) std::printf("channel filter %2.0f MHz wide: %.1f of 600 from the tone inside it at the most\n", width, worst);
    Random rng{0x2545f4914f6cdd1dull};
    size_t k = 0;
    const std::pair<const char *, std::function<size_t()>> cuts[] = {
        {"4096", [] { return size_t(4096); }},   {"2047", [] { return size_t(2047); }},
        {"1664", [] { return size_t(1664); }},   {"13", [] { return size_t(13); }},
        {"1 to 5", [&k] { return size_t(1 + k++ % 5); }},
        {"1 to 3000", [&rng] { return size_t(1 + rng.uniform() * 3000); }},
    };
    for (const auto &[name, next] : cuts) {
      const auto d = run(next);
      const double off = std::max(apart(whole.first, d.first, 0), apart(whole.second, d.second, 0));
      const bool ok = d.first.size() == n && d.second.size() == n && off < 0.01;
      CHECK(ok);
      if (shown(ok)) std::printf("channel filter %2.0f MHz wide, chunks of %s: %.6f of 600 from whole chunks' at the most\n", width, name, off);
    }
  }
}

// A weak signal's levels are pulled towards the middle of the band, and the sync depth they give is too shallow:
// sized by that alone, the filter is narrow enough to take the sync tip off a transmitter that swings wide (see
// channel_filter.h). The spectrum shows where the carrier goes, noise or not. A carrier with its sync tip 4.3 MHz
// under its middle (blanking 2 MHz under, the picture up to 3.4 over), the noise as strong as half of it (3 dB under
// it in 20 MHz), the stream's own 0 Hz with the adapter's DC on it 2 MHz under the carrier: the spectrum has the tip
// and the top where they are; levels that read 1.15 MHz deep alone ask for 7 MHz (their middle 0.4 MHz over the
// carrier's), with the spectrum 12 (its edge 1.25 MHz beyond the tip). The same upside down. Noise alone shows no
// carrier, and the filter is as wide as the levels say. With the adapter's DC on the tip (left out of the spectrum)
// the tip is taken to be at the DC, and the filter is 11 MHz.
static void the_channel_filter_reaches_a_deep_sync_tip() {
  constexpr double fs = 20e6, shift = 2e6;
  constexpr float tip = -4.3f, blank = -2.0f, black = -1.5f, white = 3.4f;
  const ChannelFilter::Sync shrunk{false, 10.f, -1.6f, -0.45f, 0.f, 1.f};  // noisy, 1.15 MHz deep
  // The mixed stream as look() gets it (the carrier's middle at 0), 0.15 s of it: a line of 1271 samples (63.55 us),
  // its hsync 4.7 us, then 4.7 us of blanking, then the picture from black to white.
  const auto stream = [&](bool carrier, float way, double sh) {
    const size_t n = static_cast<size_t>(0.15 * fs);  // (a tenth of a second is one look)
    std::vector<float> r(n), q(n);
    Random rng{0x853c49e6748fea9bull};
    double ph = 0;
    for (size_t i = 0; i < n; i++) {
      const double t = static_cast<double>(i % 1271) / fs * 1e6;
      const double mhz = t < 4.7 ? tip : t < 9.4 ? blank : black + (white - black) * (t - 9.4) / (63.55 - 9.4);
      ph = std::remainder(ph + 2 * M_PI * way * mhz * 1e6 / fs, 2 * M_PI);
      const double a = carrier ? kSize : 0;
      const double dc = 2 * M_PI * -sh / fs * static_cast<double>(i);  // (the adapter's DC, where the stream's 0 Hz is)
      // the noise: Gaussian (Box-Muller), as strong as half the carrier
      const double u1 = std::max(rng.uniform(), 1e-12), u2 = rng.uniform(), g = kSize / 2 * std::sqrt(-2 * std::log(u1));
      r[i] = static_cast<float>(a * std::cos(ph) + 0.2 * kSize * std::cos(dc) + g * std::cos(2 * M_PI * u2));
      q[i] = static_cast<float>(a * std::sin(ph) + 0.2 * kSize * std::sin(dc) + g * std::sin(2 * M_PI * u2));
    }
    return std::pair(r, q);
  };
  // what the spectrum shows of it, and how wide the filter then goes for the shrunk levels
  struct Seen {
    CarrierSpan::Span span;
    float width;
  };
  const auto seen = [&](bool carrier, float way, bool looked, double sh) {
    ChannelFilter f(fs, fs, sh);
    if (looked) {
      const auto [r, q] = stream(carrier, way, sh);
      for (size_t at = 0; at < r.size(); at += 4096)
        f.look(r.data() + at, q.data() + at, static_cast<int>(std::min<size_t>(4096, r.size() - at)));
    }
    ChannelFilter::Sync s = shrunk;
    s.sign = way;
    for (int k = 0; k < 20; k++) f.steer(s, 0.1);
    f.retune();
    return Seen{f.span(), f.in_use().width};
  };
  const Seen levels_alone = seen(true, 1, false, shift), up = seen(true, 1, true, shift), down = seen(true, -1, true, shift),
             none = seen(false, 1, true, shift);
  // the stream's own 0 Hz (the adapter's DC, left out) 0.3 MHz above the tip: the carrier ends short of it, and the tip
  // is taken to be at the DC (4.4 MHz from the levels' middle: a tip can be that deep)
  const Seen hidden = seen(true, 1, true, 4.0e6);
  const bool ok = levels_alone.width == 7 && up.span.found() && std::fabs(up.span.lo - tip) < 0.5f &&
                  up.span.hi > white - 0.6f && up.span.hi < white + 0.5f && up.width == 12 && down.span.found() &&
                  std::fabs(down.span.hi + tip) < 0.5f && down.span.lo < -white + 0.6f && down.width == 12 &&
                  !none.span.found() && none.width == 7 && hidden.span.found() &&
                  hidden.width == 11;
  CHECK(ok);
  if (shown(ok))
    std::printf("a sync tip at %.1f MHz under 3 dB of noise: the spectrum has the carrier from %.2f to %.2f MHz (upside down "
                "%.2f to %.2f; noise alone: %s), the filter %.0f MHz wide (%.0f upside down; by the levels alone %.0f, "
                "noise alone %.0f); the tip in the DC: the carrier from %.2f MHz, the filter %.0f MHz wide\n",
                tip, up.span.lo, up.span.hi, down.span.lo, down.span.hi, none.span.found() ? "a carrier" : "none", up.width,
                down.width, levels_alone.width, none.width, hidden.span.lo, hidden.width);
}

// 16-bit floats against 32-bit (an arm64 core with the arithmetic only): at 40 MS/s the mixer and the halfband in
// 16-bit floats read a carrier as the 32-bit ones do, within 0.003 MHz RMS and 0.015 at any one output (measured:
// 0.0012 to 0.0013 RMS, 0.007 to 0.009 at the most, of a carrier swinging 2.3 MHz either way; a picture's black to
// white is 3 to 5 MHz, so a tenth of an 8-bit level RMS). A 16-bit float keeps 1 part in 2048 of each sample, about
// what the 12-bit ADC gives, and so the same at every size: from a carrier at the ADC's full scale (2048; the
// largest of the 16-bit sums then stay more than ten times under the 65504 a 16-bit float holds) down to one of 4
// steps. (The channel filter in 16-bit: the tests above in their 16-bit round, and the one below.)
static void sixteen_bits_read_as_thirty_two() {
  constexpr double fs = 40e6, tuned = 10;
  const auto f = [](size_t i) {
    return 2.0 * std::sin(2 * M_PI * 15.7e3 * i / fs) + 0.3 * std::sin(2 * M_PI * 1.1e6 * i / fs);
  };
  for (const double size : {2047.0, 1000.0, 30.0, 4.0}) {
    auto x = carrier(fs, 32 * 8192, tuned, f, cf(3, -2));
    for (cf &v : x) v *= static_cast<float>(size / kSize);
    const auto run = [&](bool in16) {
      FrontEnd fe = front_end(fs, tuned, true, in16);
      return demod(fe, x, [] { return size_t(8192); });
    };
    const auto a = run(false), b = run(true);
    const double off = apart(a, b, 100);
    double ss = 0;
    for (size_t i = 100; i < std::min(a.size(), b.size()); i++) ss += (double(a[i]) - b[i]) * (double(a[i]) - b[i]);
    const double rms = std::sqrt(ss / static_cast<double>(std::max<size_t>(a.size(), 101) - 100));
    const bool ok = a.size() == b.size() && off < 0.015 && rms < 0.003;
    CHECK(ok);
    if (shown(ok))
      std::printf("16-bit against 32-bit, a carrier of %4.0f steps: %.6f MHz apart at the most, %.6f MHz RMS\n", size,
                  off, rms);
  }
}

#if defined(__aarch64__)
// Samples that are 16-bit floats already (the combiner's) give what the same samples as 32-bit floats give, but for the
// DC's mean, which is added up another way: a hundredth of an 8-bit level at the most. By the halfband alone and with
// the channel filter in, however the stream is cut, and the two kinds by turns.
static void samples_in_16_bit_floats() {
  constexpr double fs = 40e6;
  const auto x = carrier(fs, 60000, 7, [](size_t i) { return 2.0 * std::sin(2 * M_PI * 15.7e3 * i / 40e6); }, cf(9, -6));
  IqBlock all;
  all.as_halves(x.size());
  std::vector<cf> y(x.size());  // the same samples, as 32-bit floats
  for (size_t i = 0; i < x.size(); i++) {
    all.r[i] = half::to16(x[i].real()), all.i[i] = half::to16(x[i].imag());
    y[i] = cf(half::to32(all.r[i]), half::to32(all.i[i]));
  }
  for (const size_t chunk : {size_t(8192), size_t(4096), size_t(1001), size_t(40)})
    for (const bool filter : {false, true}) {
      FrontEnd floats = front_end(fs, 7, filter, true), halves = front_end(fs, 7, filter, true);
      FrontEnd turns = front_end(fs, 7, filter, true);
      CHECK(halves.takes_halves() && !front_end(fs, 7, filter, false).takes_halves());
      double most = 0;
      bool sizes = true;
      size_t call = 0;
      Demodulated a, b, c;
      IqBlock part, same;
      for (size_t at = 0; at < x.size(); at += chunk, call++) {
        const size_t n = std::min(chunk, x.size() - at);
        part.as_halves(n);
        std::copy_n(&all.r[at], n, part.r.begin());
        std::copy_n(&all.i[at], n, part.i.begin());
        std::copy_n(&y[at], n, same.as_floats(n).begin());
        floats.demod(same, a);
        halves.demod(part, b);
        turns.demod(call % 3 ? part : same, c);
        sizes = sizes && a.d.size() == b.d.size() && a.d.size() == c.d.size();
        most = std::max({most, apart(a.d, b.d, at ? 0 : 50), apart(a.d, c.d, at ? 0 : 50)});
      }
      const bool ok = sizes && most < 0.012;
      CHECK(ok);
      if (shown(ok))
        std::printf("16-bit samples in, %zu at a time%s: %.6f MHz apart at the most\n", chunk, filter ? ", filter" : "", most);
    }
}

// The channel filter's 16-bit run (run16: the halfband's 16-bit samples straight in) gives what its run() in 16-bit
// gives of the same samples made 32-bit, to the bit, however the stream is cut.
static void the_channel_filters_16_bit_run() {
  constexpr int P = ChannelFilter::kHistory;
  constexpr double fs = 20e6;
  const size_t n = 30000;
  std::vector<uint16_t> r16(n), q16(n);
  for (size_t i = 0; i < n; i++) {
    const double a = 600 * std::cos(2 * M_PI * 1e6 * i / fs) + 300 * std::cos(2 * M_PI * 9e6 * i / fs);
    r16[i] = half::to16(static_cast<float>(a));
    q16[i] = half::to16(static_cast<float>(600 * std::sin(2 * M_PI * 1e6 * i / fs) + 150));
  }
  for (const size_t chunk : {size_t(2048), size_t(1000), size_t(7)}) {
    for (const float depth : {1.2f, 1.6f, 2.2f}) {  // 7, 9 and 13 MHz wide
      ChannelFilter f32(fs, fs, 0, true, true), f16(fs, fs, 0, true, true);  // (run() of 32-bit, run16() of 16-bit)
      const ChannelFilter::Sync s{false, 10.f, -4.f, -4.f + depth, depth, 1.f};
      for (ChannelFilter *f : {&f32, &f16}) {
        for (int k = 0; k < 20; k++) f->steer(s, 0.1);
        f->retune();
      }
      bool same = true;
      std::vector<float> cr, cq;
      std::vector<uint16_t> hr, hq;
      for (size_t at = 0; at < n; at += chunk) {
        const size_t m = std::min(chunk, n - at);
        cr.assign(m + P, 0.f), cq.assign(m + P, 0.f);
        hr.assign(m + P + ChannelFilter::kRun16Over, 0), hq.assign(m + P + ChannelFilter::kRun16Over, 0);
        for (size_t i = 0; i < m; i++) {
          cr[P + i] = half::to32(r16[at + i]), cq[P + i] = half::to32(q16[at + i]);
          hr[P + i] = r16[at + i], hq[P + i] = q16[at + i];
        }
        const ChannelFilter::Stream a = f32.run(cr.data(), cq.data(), static_cast<int>(m));
        const ChannelFilter::Stream16 b = f16.run16(hr.data(), hq.data(), static_cast<int>(m));
        for (size_t i = 0; i < m; i++) same = same && a.r[i] == half::to32(b.r[i]) && a.q[i] == half::to32(b.q[i]);
      }
      CHECK(same);
      if (shown(same))
        std::printf("channel filter %2.0f MHz wide, 16-bit run in chunks of %zu: %s\n", f16.in_use().width, chunk,
                    same ? "the same" : "DIFFERENT");
    }
  }
}
#endif

int main() {
  for (const bool in16 : {false, true}) {
    if (in16 && !half::cpu_has_fp16()) {
      std::printf("demod: no 16-bit float arithmetic on this machine: 32-bit floats only\n");
      break;
    }
    g_half = in16;
    if (std::getenv("KP_TEST_VERBOSE")) std::printf("---- in %s floats\n", in16 ? "16-bit" : "32-bit");
    a_carrier_reads_its_distance();
    a_moving_carrier_is_followed();
    the_stream_cut_anywhere();
    the_channel_filter_cut_anywhere();
    the_channel_filter_reaches_a_deep_sync_tip();
  }
  g_half = false;
  if (half::cpu_has_fp16()) {
    sixteen_bits_read_as_thirty_two();
#if defined(__aarch64__)
    samples_in_16_bit_floats();
    the_channel_filters_16_bit_run();
#endif
  }
  std::printf("demod: %d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
