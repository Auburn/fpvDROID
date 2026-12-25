// kp_demod_tests: the front end's demod() half by itself (video.h, demodulator.h) and its channel filter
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
#include "history.h"
#include "lanes.h"
#include "video.h"

using namespace kp;

static int g_checks = 0, g_failed = 0;
static bool g_half = false;  // the tests' round in 16-bit floats (DecoderOpts::half_floats)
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
// comes kFirHistory / 2 + kTrackDelay samples later, filter in or out: by half its length and by what follows a weak
// signal's carrier behind it).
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
// followed that (AdapterLines::kOver).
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

// ... from a tuning the mixer's table cannot turn by, too: it goes round in 4096 samples, and brings the nearest
// frequency to 0 that turns a whole number of times in those (half a step off at the most, 4.9 kHz at 40 MS/s); what is
// left is given back with the output. In the mean over a long stretch, which nothing but that moves.
static void a_tuning_between_the_tables_frequencies() {
  for (const double fs : {20e6, 40e6}) {
    const double grid = fs / 4096e6;
    for (const double off : {0.0, 0.3, 0.49, -0.49}) {
      const double tuned = (717 + off) * grid;
      const auto x = carrier(fs, 40 * 8192, tuned + 1.25, [](size_t) { return 0.0; });
      FrontEnd fe = front_end(fs, tuned);
      const auto d = demod(fe, x, [] { return size_t(3001); });
      double mean = 0;
      for (size_t i = d.size() / 2; i < d.size(); i++) mean += d[i];
      mean = mean / static_cast<double>(d.size() - d.size() / 2) - 1.25;
      const bool ok = std::fabs(mean) < 0.1 * grid;
      CHECK(ok);
      if (shown(ok))
        std::printf("%2.0f MS/s, tuned %+.2f of a step beside the table's: %.6f MHz off in the mean\n", fs / 1e6, off, mean);
    }
  }
}

// A carrier that moves is followed: the output is where the carrier was, as late as the halfband makes it (its 19
// taps: 9 samples of the stream, and the discriminator's half step). And at 40 MS/s what is outside the halfband's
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
        // i = j at 20 MS/s, and at 40 MS/s the mean of the two turns about 2 j - 9.5)
        const double at = fs >= 40e6 ? 2.0 * j - 9.5 : static_cast<double>(j);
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
          {"4096 forty times, then 1 to 100", false, [n = 0, &rng]() mutable {
             return n++ < 40 ? size_t(4096) : size_t(1 + rng.uniform() * 100);
           }},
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

// What the adapter adds to one antenna's samples itself (adapter_lines.h), its DC line and its clock's, is taken off them:
// of a faint carrier the same comes out with them in it as without, in whole banks and in calls of any length, wherever
// the clock's line is and however large the samples are.
static void the_adapters_lines_are_taken_off() {
  struct Case {
    double fs, clock_mhz, tuned;  // (the clock's line 6 or 7 MHz from the carrier: the halving leaves that in)
    float full_scale = 2048;
  };
  for (const Case &c : {Case{40e6, 5, 12}, Case{40e6, 10, 4}, Case{40e6, -15, -8}, Case{20e6, 5, -2}, Case{20e6, -5, 2},
                        Case{40e6, 10, 4, 32768}}) {
    const size_t n = 60 * 8192;
    auto x = carrier(c.fs, n, c.tuned, [&](size_t i) { return 1.5 * std::sin(2 * M_PI * 15.7e3 * static_cast<double>(i) / c.fs); });
    for (cf &v : x) v *= static_cast<float>(20 / kSize);
    auto with = x;
    add_carrier(with, c.fs, c.clock_mhz, 3 / kSize);
    for (cf &v : with) v += cf(6, -4);
    for (auto *const samples : {&x, &with})
      for (cf &v : *samples) v *= c.full_scale / 2048;
    for (const bool whole : {true, false}) {
      const auto run = [&](const std::vector<cf> &samples) {
        DecoderOpts o;
        o.channel_filter = false, o.half_floats = g_half, o.full_scale = c.full_scale, o.clock_hz = c.clock_mhz * 1e6;
        FrontEnd fe(c.fs, c.tuned * 1e6, [](const Frame &) {}, o);
        Random cuts{0x9e3779b97f4a7c15ull};
        return demod(fe, samples, [&] { return whole ? size_t(8192) : size_t(1 + cuts.uniform() * 5000); });
      };
      const auto bare = run(x), d = run(with);
      double sq = 0;
      for (size_t i = d.size() / 2; i < d.size(); i++) sq += (double(d[i]) - bare[i]) * (double(d[i]) - bare[i]);
      const double rms = std::sqrt(sq / static_cast<double>(d.size() - d.size() / 2));
      const bool ok = d.size() == bare.size() && rms < 0.01;
      CHECK(ok);
      if (shown(ok))
        std::printf("%2.0f MS/s, the clock's line at %+.0f MHz, full scale %.0f, calls of %s: %.6f MHz RMS from what comes without\n",
                    c.fs / 1e6, c.clock_mhz, double(c.full_scale), whole ? "8192" : "any length", rms);
    }
  }
}

// The stream upside down (every Q negated, the tuning the other side) comes out as the negative, to the bit, in noise as
// large as the carrier. But for a sample exactly half a turn from the one before it, which 16-bit floats have now and
// then: that is half the rate, up or down.
static void a_stream_upside_down() {
  for (const double fs : {20e6, 40e6}) {
    const double tuned = fs / 8e6, half_rate = 10;  // (the output is at 20 MS/s)
    auto x = carrier(fs, 64 * 8192, tuned, [fs](size_t i) { return 2.0 * std::sin(2 * M_PI * 15.7e3 * i / fs); });
    Random rng{0x94d049bb133111ebull};
    for (cf &v : x) v += cf(static_cast<float>(2000 * (rng.uniform() - 0.5)), static_cast<float>(2000 * (rng.uniform() - 0.5)));
    std::vector<float> d[2];
    for (const bool down : {false, true}) {
      FrontEnd fe = front_end(fs, down ? -tuned : tuned, true);
      if (down)
        for (cf &v : x) v = std::conj(v);
      d[down] = demod(fe, x, [] { return size_t(8192); });
    }
    size_t others = 0, halves = 0;
    for (size_t i = 0; i < d[0].size(); i++) {
      if (d[0][i] == -d[1][i]) continue;
      if (std::fabs(d[0][i]) > half_rate - 0.01 && std::fabs(d[1][i]) > half_rate - 0.01) halves++;
      else others++;
    }
    const bool ok = d[0].size() == d[1].size() && others == 0 && halves <= (g_half ? d[0].size() / 10000 : 0);
    CHECK(ok);
    if (shown(ok))
      std::printf("%2.0f MS/s, the stream upside down: %zu of %zu outputs are not the negative, and %zu exactly half a turn\n",
                  fs / 1e6, others, d[0].size(), halves);
  }
}

// The channel filter by itself, in: what is inside its width goes through whole, what is well outside does not, and
// a stream cut into chunks of any length comes out as it does in whole ones. At its narrowest and at its widest. In N's
// arithmetic (lanes.h).
template <class N> static void the_channel_filter_cut_anywhere() {
  using Fir = EvenFir<N>;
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
      ChannelFilter f(fs, fs, 0, true);
      const ChannelFilter::Sync s{false, 10.f, -4.f, -4.f + depth, depth, 1.f};
      for (int k = 0; k < 20; k++) f.steer(s, 0.1);
      f.retune();
      width = f.in_use().width;
      Fir fir;
      fir.set(f.taps());
      const auto filtered = [&](const std::vector<float> &x, const std::vector<size_t> &chunks) {
        WithHistory<typename N::T, Fir::kFront> in(4096 + Fir::kOver);
        std::vector<typename N::T> y(4096 + Fir::kOver);
        std::vector<float> out;
        for (size_t at = 0; const size_t m : chunks) {
          typename N::T *c = in.next(static_cast<int>(m));
          for (size_t i = 0; i < m; i++) c[i] = N::from(x[at + i]);
          fir.run(c, static_cast<int>(m), y.data());
          for (size_t i = 0; i < m; i++) out.push_back(N::value(y[i]));
          at += m;
        }
        return out;
      };
      std::vector<size_t> chunks;
      for (size_t at = 0; at < n; at += chunks.back()) chunks.push_back(std::min(next(), n - at));
      return std::pair(filtered(r, chunks), filtered(q, chunks));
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

// 16-bit floats against 32-bit (an arm64 core with the arithmetic only): demod() in 16-bit floats reads a carrier as it
// does in 32-bit ones, within 0.003 MHz RMS and 0.015 at any one output (measured, of a carrier swinging 2.3 MHz either
// way: 0.0009 to 0.0010 RMS and 0.005 at the most at 20 MS/s, 0.0014 to 0.0015 and 0.009 at 40; a picture's black to
// white is 3 to 5 MHz, so a tenth of an 8-bit level RMS). A 16-bit float keeps 1 part in 2048 of each sample, about what
// the 12-bit ADC gives, and so the same at every size: from a carrier at the ADC's full scale (2048) down to one of 4
// steps.
static void sixteen_bits_read_as_thirty_two() {
  for (const double fs : {20e6, 40e6}) {
    const double tuned = fs / 4e6;
    const auto f = [fs](size_t i) {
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
        std::printf("%2.0f MS/s, 16-bit against 32-bit, a carrier of %4.0f steps: %.6f MHz apart at the most, %.6f MHz RMS\n",
                    fs / 1e6, size, off, rms);
    }
  }
}

// Samples of another size than the adapter's counts, which DecoderOpts::full_scale says: of a strong carrier and a faint
// one the same comes out, in 16-bit floats too, which without it have no room for an int16's full scale.
static void samples_of_another_size() {
  const auto swing = [](size_t i) { return 2.0 * std::sin(2 * M_PI * 15.7e3 * i / 40e6); };
  const auto of = [&](double size, float full_scale) {
    auto x = carrier(40e6, 8 * 8192, 10, swing, cf(3, -2));
    for (cf &v : x) v *= static_cast<float>(size / kSize) * full_scale / 2048;
    DecoderOpts o;
    o.half_floats = g_half;
    o.full_scale = full_scale;
    FrontEnd fe(40e6, 10e6, [](const Frame &) {}, o);
    return demod(fe, x, [] { return size_t(8192); });
  };
  for (const double size : {2047.0, 20.0})
    for (const float full_scale : {1.f, 32768.f}) {
      const double most = apart(of(size, 2048), of(size, full_scale), 100);
      const bool ok = most < 0.015;
      CHECK(ok);
      if (shown(ok))
        std::printf("a carrier of %.0f/2048, full scale %g: %.6f MHz apart at the most\n", size, double(full_scale), most);
    }
}

#if defined(__aarch64__)
// Samples that are 16-bit floats already (the combiner's) give what the same samples as 32-bit floats give, but for
// what the DC's mean makes of those: a tenth of an 8-bit level at the most. At either rate, with the channel filter to
// come in and without, and the two kinds by turns. And however the stream is cut: nothing goes by the chunk.
static void samples_in_16_bit_floats() {
  for (const double fs : {20e6, 40e6}) {
    const double tuned = fs / 8e6;
    const auto x = carrier(fs, 60000, tuned, [fs](size_t i) { return 2.0 * std::sin(2 * M_PI * 15.7e3 * i / fs); });
    IqBlock all;
    all.as_halves(x.size());
    std::vector<cf> y(x.size());  // the same samples, as 32-bit floats
    for (size_t i = 0; i < x.size(); i++) {
      all.r[i] = half::to16(x[i].real()), all.i[i] = half::to16(x[i].imag());
      y[i] = cf(half::to32(all.r[i]), half::to32(all.i[i]));
    }
    // kinds: 0 all in 32-bit floats, 1 all in 16-bit ones, 2 by turns
    const auto run = [&](bool filter, size_t chunk, int kinds) {
      FrontEnd fe = front_end(fs, tuned, filter, true);
      CHECK(fe.takes_halves() && !front_end(fs, tuned, filter, false).takes_halves());
      std::vector<float> out;
      Demodulated d;
      IqBlock part;
      for (size_t at = 0, call = 0; at < x.size(); at += chunk, call++) {
        const size_t n = std::min(chunk, x.size() - at);
        if (kinds == 1 || (kinds == 2 && call % 3)) {
          part.as_halves(n);
          std::copy_n(&all.r[at], n, part.r.begin()), std::copy_n(&all.i[at], n, part.i.begin());
        } else {
          std::copy_n(&y[at], n, part.as_floats(n).begin());
        }
        fe.demod(part, d);
        out.insert(out.end(), d.d.begin(), d.d.end());
      }
      return out;
    };
    for (const bool filter : {false, true}) {
      const auto whole = run(filter, 8192, 1);
      const auto check = [&](const char *what, const std::vector<float> &d, double least) {
        const double most = apart(whole, d, 50);
        const bool ok = d.size() == whole.size() && whole.size() == x.size() / (fs >= 40e6 ? 2 : 1) && most < least;
        CHECK(ok);
        if (shown(ok))
          std::printf("%2.0f MS/s, 16-bit samples in%s against %s: %.6f MHz apart at the most\n", fs / 1e6,
                      filter ? ", filter" : "", what, most);
      };
      check("32-bit ones", run(filter, 8192, 0), 0.012);
      check("both by turns", run(filter, 4096, 2), 0.012);
      check("1001 at a time", run(filter, 1001, 1), 0.01);
      check("40 at a time", run(filter, 40, 1), 0.01);
    }
  }
}
#endif

// No DC is looked for in samples that say it is off them, the combiner's: a carrier that stands still where it was, at
// the stream's own 0 Hz, is not one. (Looked for all the same, the carrier itself was taken off, and what was left of it
// read as anything.) In 32-bit floats and, where demod() counts in them, in 16-bit ones.
static void a_carrier_at_the_dc_point() {
  for (const double fs : {20e6, 40e6})
    for (const bool halves : {false, true}) {
      if (halves && !g_half) break;
      const double tuned = fs / 8e6;
      FrontEnd fe = front_end(fs, tuned, true);
      Demodulated d;
      IqBlock b;
      double worst = 0;
      for (int k = 0; k < 20; k++) {
#if defined(__aarch64__)
        if (halves) {
          b.as_halves(8192);
          std::fill(b.r.begin(), b.r.end(), half::to16(600.f));
          std::fill(b.i.begin(), b.i.end(), half::to16(-350.f));
        } else
#endif
        {
          std::fill_n(b.as_floats(8192).begin(), 8192, cf(600, -350));
          b.adapter_lines = false;
        }
        fe.demod(b, d);
        for (size_t i = k ? 0 : 100; i < d.d.size(); i++) worst = std::max(worst, std::fabs(d.d[i] + tuned));
      }
      const bool ok = worst < 0.01;
      CHECK(ok);
      if (shown(ok))
        std::printf("%2.0f MS/s, %d-bit samples in, a carrier at the DC point: %.6f MHz off at the most\n", fs / 1e6,
                    halves ? 16 : 32, worst);
    }
}

int main() {
  for (const bool in16 : {false, true}) {
    if (in16 && !half::cpu_has_fp16()) {
      std::printf("demod: no 16-bit float arithmetic on this machine: 32-bit floats only\n");
      break;
    }
    g_half = in16;
    if (std::getenv("KP_TEST_VERBOSE")) std::printf("---- in %s floats\n", in16 ? "16-bit" : "32-bit");
    a_carrier_reads_its_distance();
    a_tuning_between_the_tables_frequencies();
    a_moving_carrier_is_followed();
    the_stream_cut_anywhere();
    the_adapters_lines_are_taken_off();
    a_carrier_at_the_dc_point();
    a_stream_upside_down();
    if (!in16) the_channel_filter_cut_anywhere<Lanes32>();
#if defined(__aarch64__)
    else the_channel_filter_cut_anywhere<Lanes16>();
#endif
    the_channel_filter_reaches_a_deep_sync_tip();
    samples_of_another_size();
  }
  g_half = false;
  if (half::cpu_has_fp16()) {
    sixteen_bits_read_as_thirty_two();
#if defined(__aarch64__)
    samples_in_16_bit_floats();
#endif
  }
  std::printf("demod: %d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
