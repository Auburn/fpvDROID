// kp_combiner_tests: the two-antenna combiner (radio/combine.h) and what it takes a bank's words by (bank_paths.h), on
// two antennas' worth of one transmitter that the tests make (ctest: "combiner", an entry a case). Plain checks, as in
// radio_tests.cpp. KP_TEST_VERBOSE: every case's numbers. Combining in 16-bit floats is tested on an arm64 core that has
// them, and nowhere else.
//   kp_combiner_tests NAME...   those cases alone (cases.h)
//   kp_combiner_tests --time    what the combiner costs a sample, combining and in select mode (Best)
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iterator>
#include <random>
#include <utility>
#include <vector>

#include "bank_paths.h"
#include "capture_pack.h"
#include "cases.h"
#include "combine.h"
#include "half.h"

using namespace kp;

static int g_checks = 0, g_failed = 0;
#define CHECK(c)                                                                  \
  do {                                                                            \
    g_checks++;                                                                   \
    if (!(c)) {                                                                   \
      g_failed++;                                                                 \
      std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c);  \
    }                                                                             \
  } while (0)

// Two antennas' worth of one transmitter, n samples at 40 MS/s. A carrier of constant envelope whose frequency
// wanders like FM video (rms 0.4 rad a sample, ~2.5 MHz, with a correlation time of ~10 samples), made on a grid
// kFine times finer than the samples so that path B can lead path A by a fraction of a sample: B = j A / 2, `lead`
// samples ahead (in steps of 1 / kFine; negative: behind). Each path has noise of its own (~27 dB SNR on A).
// flat: a bare carrier instead, which correlates the same at every lag (no lag can be told, as on a flat picture).
// amp_a, amp_b: each path's carrier size at sample i instead of 1000 and 500 (a fade); phase_a: A's phase at each
// sample, as sent.
struct TwoPaths {
  std::vector<cf> a, b;
};
using Amp = std::function<float(size_t)>;

static TwoPaths two_paths(size_t n, double lead, bool flat, unsigned seed, const Amp &amp_a = nullptr,
                          const Amp &amp_b = nullptr, std::vector<double> *phase_a = nullptr) {
  constexpr int kFine = 10, kPad = 16;  // fine steps a sample; samples generated either side for the lead
  const int lb = static_cast<int>(std::lround(lead * kFine));
  std::mt19937 rng(seed);
  std::normal_distribution<float> nd(0.f, 1.f);
  // the frequency, a sample at a time: white noise through a one-pole low-pass (alpha 0.1: rms out = in * 0.229)
  const size_t m = n + 2 * kPad;
  std::vector<double> w(m + 1);
  double u = 0;
  for (size_t i = 0; i <= m; i++) {
    u += (1.74 * nd(rng) - u) * 0.1;
    w[i] = flat ? 0.3 : u;
  }
  // the phase on the fine grid (the frequency straight between samples), kept where either path needs it
  std::vector<double> ph(m * kFine + 1);
  double p = 0;
  for (size_t i = 0; i < m; i++)
    for (int f = 0; f < kFine; f++) {
      ph[i * kFine + f] = p;
      p += (w[i] + (w[i + 1] - w[i]) * f / kFine) / kFine;
    }
  ph[m * kFine] = p;
  TwoPaths t;
  t.a.resize(n);
  t.b.resize(n);
  if (phase_a) phase_a->resize(n);
  for (size_t i = 0; i < n; i++) {
    const double pa = ph[(i + kPad) * kFine], pb = ph[(i + kPad) * kFine + lb];
    const double ga = amp_a ? amp_a(i) : 1000, gb = amp_b ? amp_b(i) : 500;
    t.a[i] = cf(static_cast<float>(ga * std::cos(pa)) + 30 * nd(rng), static_cast<float>(ga * std::sin(pa)) + 30 * nd(rng));
    t.b[i] = cf(static_cast<float>(-gb * std::sin(pb)) + 30 * nd(rng), static_cast<float>(gb * std::cos(pb)) + 30 * nd(rng));
    if (phase_a) (*phase_a)[i] = pa;
  }
  return t;
}

// The banks of t through the combiner, as the radio hands them over (8192 samples, ~205 us at 40 MS/s), and what
// came out. Each process() gives the measurement one slice, and 64 slices make a verdict: 64 banks are one
// measurement.
static constexpr size_t kBank = 8192, kVerdict = 64 * kBank;

static std::vector<cf> feed(Combiner &c, const TwoPaths &t, size_t from = 0, size_t to = SIZE_MAX) {
  std::vector<cf> out;
  std::vector<cf> a(kBank);
  for (size_t at = from; at + kBank <= std::min(to, t.a.size()); at += kBank) {
    std::copy(t.a.begin() + at, t.a.begin() + at + kBank, a.begin());
    c.process(a.data(), t.b.data() + at, kBank);
    out.insert(out.end(), a.begin(), a.end());
  }
  return out;
}

static void combiner_starts_with_no_offset() {
  Combiner c(40e6);
  const Combiner::Stats s = c.take_stats();
  CHECK(s.lag == 0 && !s.lag_measured);
}

static void combiner_measures_the_offset() {
  for (const int lead : {6, 3, 0, -1}) {
    const TwoPaths t = two_paths(2 * kVerdict, lead, false, 11 + lead);
    Combiner c(40e6);
    feed(c, t, 0, kVerdict);
    Combiner::Stats s = c.take_stats();
    CHECK(s.lag == lead && s.lag_measured);
    // and with it undone, the two paths are the one signal (but for the noise)
    feed(c, t, kVerdict);
    s = c.take_stats();
    CHECK(s.coherence > 0.95f);
  }
}

// A flat picture lets no lag stand out: the combiner keeps what it has, a measured lag or the 0 it started from.
// (A verdict is followed by half a second without measuring; reset() starts a measurement at once.)
static void combiner_flat_picture_keeps_what_it_has() {
  Combiner c(40e6);
  feed(c, two_paths(kVerdict, 6, true, 3));
  Combiner::Stats s = c.take_stats();
  CHECK(s.lag == 0 && !s.lag_measured);
  c.reset(40e6, 0.0);  // a new carrier with something in its picture
  feed(c, two_paths(kVerdict, 6, false, 4));
  CHECK(c.take_stats().lag == 6);
  c.reset(40e6, 0.0);  // and another, on which nothing can be measured
  feed(c, two_paths(kVerdict, 6, true, 5));
  s = c.take_stats();
  CHECK(s.lag == 6 && s.lag_measured);
}

// The offset belongs to the adapter: a new carrier or a fallback starts from the one measured at its rate.
static void combiner_keeps_a_measured_offset_per_rate() {
  Combiner c(40e6);
  feed(c, two_paths(kVerdict, 6, false, 6));
  CHECK(c.take_stats().lag == 6);
  c.reset(40e6, 0.0);
  Combiner::Stats s = c.take_stats();
  CHECK(s.lag == 6 && s.lag_measured);
  c.reset(20e6, 0.0);  // nothing measured at 20 MS/s yet
  s = c.take_stats();
  CHECK(s.lag == 0 && !s.lag_measured);
  feed(c, two_paths(kVerdict, 3, false, 7));
  CHECK(c.take_stats().lag == 3);
  c.reset(40e6, 0.0);
  CHECK(c.take_stats().lag == 6);
  c.reset(20e6, 0.0);
  CHECK(c.take_stats().lag == 3);
}

// Half way between two samples the verdict stays with the lag in use while the other is about as good, so that it
// does not flip between them. The 0 a stream starts from is not a lag in use in that sense: the first verdict on
// an offset of -0.6 samples (lag -1 a little better than lag 0) is -1.
static void combiner_first_verdict_is_not_held_to_the_start() {
  const TwoPaths t = two_paths(kVerdict, -0.6, false, 8);
  Combiner c(40e6);
  feed(c, t);
  const Combiner::Stats s = c.take_stats();
  CHECK(s.lag == -1 && s.lag_measured);
  // measured, it is held: the same offset on a new carrier, now with lag 0 a little better, stays at -1
  c.reset(40e6, 0.0);
  feed(c, two_paths(kVerdict, -0.4, false, 9));
  CHECK(c.take_stats().lag == -1);
}

// A weak signal on noise like the adapter's: a little heavier-tailed than Gaussian (each sample's noise power 1.274
// or 0.726 times its mean at random, M4 / M2^2 = 2.15; the adapter's read 2.02 to 2.2 on the antenna recordings). The
// carrier (FM-like, as two_paths) is 8.2 dB under the noise, and one path alone has it: first neither (banks 0-60), then
// B (60-260), then A (260-460). The stream is the path with the carrier. In each check, how much of the stream is each
// path: per block, |out . conj(path)| over sqrt(|out|^2 |path|^2), the mean over the blocks (the weights' angle may move
// between blocks).
static void combiner_on_a_weak_signal_uses_the_path_with_the_carrier() {
  constexpr size_t kBanks = 460, kB = 60, kA = 260;
  const size_t n = kBanks * kBank;
  std::mt19937 rng(31);
  std::normal_distribution<float> nd(0.f, 1.f);
  std::bernoulli_distribution coin(0.5);
  const float g = std::sqrt(0.15f * 200);  // carrier size: S / N = 0.15 on noise of power 200 (10 a part)
  TwoPaths t;
  t.a.resize(n);
  t.b.resize(n);
  double u = 0, p = 0;
  for (size_t i = 0; i < n; i++) {
    u += (1.74 * nd(rng) - u) * 0.1;
    p += u;
    const cf carrier(static_cast<float>(g * std::cos(p)), static_cast<float>(g * std::sin(p)));
    const auto noise = [&] {
      const float k = 10 * std::sqrt(coin(rng) ? 1.274f : 0.726f);
      return cf(k * nd(rng), k * nd(rng));
    };
    t.a[i] = noise() + (i >= kA * kBank ? carrier : cf{});
    t.b[i] = noise() + (i >= kB * kBank && i < kA * kBank ? carrier : cf{});
  }
  Combiner c(40e6);
  const auto part = [&](const std::vector<cf> &out, const std::vector<cf> &path, size_t from) {
    double sum = 0;
    size_t blocks = 0;
    for (size_t at = 0; at + Combiner::kBlock <= out.size(); at += Combiner::kBlock, blocks++) {
      std::complex<double> dot{};
      double po = 0, pp = 0;
      for (size_t i = at; i < at + Combiner::kBlock; i++) {
        dot += std::complex<double>(out[i]) * std::conj(std::complex<double>(path[from + i]));
        po += std::norm(out[i]);
        pp += std::norm(path[from + i]);
      }
      sum += std::abs(dot) / std::sqrt(po * pp);
    }
    return sum / blocks;
  };
  feed(c, t, 0, 200 * kBank);
  c.take_stats();
  std::vector<cf> out = feed(c, t, 200 * kBank, kA * kBank);
  Combiner::Stats s = c.take_stats();
  // B's carrier is read (a little under what it is: the reading leaves the part of it about the stream's middle out,
  // where the adapter's DC is) and the stream is B
  CHECK(s.snr_a_db < -16 && std::abs(s.snr_b_db + 9) < 2 && s.b_share > 0.9);
  if (std::getenv("KP_TEST_VERBOSE")) std::printf("the carrier on B: SNR A %.1f, B %.1f dB, B's share %.2f\n", s.snr_a_db, s.snr_b_db, s.b_share);
  CHECK(part(out, t.b, 200 * kBank) > 0.6 && part(out, t.a, 200 * kBank) < 0.2);
  feed(c, t, kA * kBank, 400 * kBank);  // the carrier over to A
  c.take_stats();
  out = feed(c, t, 400 * kBank, n);
  s = c.take_stats();
  CHECK(s.snr_b_db < -16 && std::abs(s.snr_a_db + 9) < 2 && s.b_share < 0.1);
  CHECK(part(out, t.a, 400 * kBank) > 0.6 && part(out, t.b, 400 * kBank) < 0.2);
}

// Two antennas on noise that is partly the same noise (antenna_weights.h), on a stream at `fs` with the carrier (FM-like,
// as two_paths) at carrier_hz. The powers are over the whole of the stream; amp[p](i): path p's carrier at sample i, turn:
// B's phase against A's; noise[p](i): the size of its noise; shared: the noises' coherence, at the phase shared_turn. lead:
// path B is so many samples ahead, signal and shared noise alike. echo[p]: a reflection on path p, kEchoLate samples after
// the direct ray and this large against it. grey: not that wandering carrier but a picture's lines, sync, porch and a flat
// picture this bright (0 black, 1 white) with a little detail.
struct Air {
  double fs = 40e6, carrier_hz = 0;
  Amp amp[2], noise[2];
  double turn = 0, shared = 0, shared_turn = 0;
  int lead = 0;
  cf echo[2] = {};
  double grey = -1;
};
constexpr size_t kEchoLate = 8;
struct OnAir {
  TwoPaths t;
  std::vector<cf> carrier;  // as sent, unit size
};
static OnAir on_air(const Air &k, size_t n, unsigned seed) {
  std::mt19937 rng(seed);
  std::normal_distribution<float> nd(0.f, std::sqrt(0.5f));  // (a complex sample of power 1)
  const size_t pad = static_cast<size_t>(std::abs(k.lead)) + kEchoLate;
  std::vector<cf> s(n + 2 * pad), z(n + 2 * pad);
  const double wander = 1.74 * 40e6 / k.fs;  // (the same MHz at any rate)
  double u = 0, p = 0.3;
  for (size_t i = 0; i < s.size(); i++) {
    u += (wander * std::sqrt(2.) * nd(rng) - u) * 0.1;
    if (k.grey >= 0) {
      const double us = std::fmod(static_cast<double>(i) / k.fs * 1e6, 63.5556);
      const double mhz = us < 4.7 ? -2.7 : us < 10.5 || us > 62 ? -1.1 : -1.1 + 3.8 * k.grey + 0.1 * u / wander;
      p += 2 * M_PI * mhz * 1e6 / k.fs;
    } else {
      p += u;
    }
    p += 2 * M_PI * k.carrier_hz / k.fs;
    s[i] = cf(static_cast<float>(std::cos(p)), static_cast<float>(std::sin(p)));
    z[i] = cf(nd(rng), nd(rng));
  }
  OnAir o;
  o.carrier.assign(s.begin() + pad, s.begin() + pad + n);
  const cf turn(std::polar(1., k.turn)), shared_turn(std::polar(1., k.shared_turn));
  const float c = static_cast<float>(std::sqrt(k.shared)), own = static_cast<float>(std::sqrt(1 - k.shared));
  for (size_t i = 0; i < n; i++) {
    const size_t at = pad + i, ahead = at + static_cast<size_t>(static_cast<int64_t>(k.lead));
    const cf na = c * z[at] + own * cf(nd(rng), nd(rng)), nb = c * shared_turn * z[ahead] + own * cf(nd(rng), nd(rng));
    o.t.a.push_back(k.amp[0](i) * (s[at] + k.echo[0] * s[at - kEchoLate]) + k.noise[0](i) * na);
    o.t.b.push_back(k.amp[1](i) * turn * (s[ahead] + k.echo[1] * s[ahead - kEchoLate]) + k.noise[1](i) * nb);
  }
  return o;
}
static Amp steady(double db) {  // a power, in dB over 100 (counts, squared)
  const float v = static_cast<float>(10 * std::pow(10, db / 20));
  return [v](size_t) { return v; };
}

// How far the carrier as sent is over all else in a stream of it, in dB: block by block (the weights move from one to the
// next), over the samples [from, to), of which x has those from x_from on.
static double carrier_over_rest(const std::vector<cf> &x, size_t x_from, const std::vector<cf> &sent, size_t from, size_t to) {
  double signal = 0, rest = 0;
  for (size_t at = from; at + Combiner::kBlock <= to; at += Combiner::kBlock) {
    std::complex<double> dot{};
    double all = 0;
    for (size_t i = at; i < at + Combiner::kBlock; i++) {
      dot += std::complex<double>(x[i - x_from]) * std::conj(std::complex<double>(sent[i]));
      all += std::norm(x[i - x_from]);
    }
    const double s = std::norm(dot) / Combiner::kBlock;
    signal += s, rest += all - s;
  }
  return 10 * std::log10(signal / rest);
}

// The best two weights can do there: h* R^-1 h, for steady signals and noises (`at`: the sample whose sizes count).
static double best_there_is(const Air &k, size_t at = 0) {
  using cd = std::complex<double>;
  const cd ha = k.amp[0](at), hb = std::polar(static_cast<double>(k.amp[1](at)), k.turn);
  const double na = std::pow(k.noise[0](at), 2), nb = std::pow(k.noise[1](at), 2);
  const cd nab = std::polar(k.shared * std::sqrt(na * nb), -k.shared_turn);  // (the mean of A's times B's conjugate)
  const double det = na * nb - std::norm(nab);
  return 10 * std::log10((std::norm(ha) * nb + std::norm(hb) * na - 2 * (std::conj(ha) * nab * hb).real()) / det);
}

struct Combined {
  double db, a, b, best;  // the stream's carrier over the rest, each path's by itself, and the best there is
};
static Combined combined(const Air &k, unsigned seed, size_t settle = 60, size_t banks = 40) {
  const OnAir o = on_air(k, (settle + banks) * kBank, seed);
  Combiner c(k.fs, k.carrier_hz);
  feed(c, o.t, 0, settle * kBank);
  const size_t from = settle * kBank, to = o.carrier.size();
  const Combined r = {carrier_over_rest(feed(c, o.t, from), from, o.carrier, from, to), carrier_over_rest(o.t.a, 0, o.carrier, from, to),
                      carrier_over_rest(o.t.b, 0, o.carrier, from, to), best_there_is(k)};
  if (std::getenv("KP_TEST_VERBOSE"))
    std::printf("combined %.2f dB; A %.2f, B %.2f, the best there is %.2f\n", r.db, r.a, r.b, r.best);
  return r;
}

// Noise the paths share is taken off: whatever the phase of the signal between the antennas against the noise's, and the
// one path as much noisier as in flight, the stream is within half a dB of the best there is.
static void combining_takes_off_the_noise_both_paths_share() {
  double over_better = 0;
  for (const double shared : {0.45, 0.72, 0.9})
    for (int q = 0; q < 4; q++) {
      const Air k{.amp = {steady(0), steady(-1)}, .noise = {steady(4), steady(0)}, .turn = 0.4 + q * M_PI / 2,
                  .shared = shared, .shared_turn = -1.6};
      const Combined r = combined(k, 100 + q);
      CHECK(r.db > r.best - 0.5 && r.db > std::max(r.a, r.b));
      over_better += (r.db - std::max(r.a, r.b)) / 12;
    }
  CHECK(over_better > 4);
}

// The same with the stream tuned beside the channel, as the app has it: the carrier is 7 MHz off the stream's middle, and so
// is where it is looked for. Each path reads as it was sent (3 and 0 dB).
static void combining_a_carrier_beside_the_middle() {
  const Air k{.carrier_hz = 7e6, .amp = {steady(3), steady(0)}, .noise = {steady(0), steady(0)}, .turn = 1, .shared = 0.72,
              .shared_turn = -1.6};
  const OnAir o = on_air(k, 100 * kBank, 115);
  Combiner c(k.fs, k.carrier_hz);
  feed(c, o.t, 0, 60 * kBank);
  c.take_stats();
  const double db = carrier_over_rest(feed(c, o.t, 60 * kBank), 60 * kBank, o.carrier, 60 * kBank, 100 * kBank);
  const Combiner::Stats s = c.take_stats();
  const bool ok = db > best_there_is(k) - 0.5 && std::abs(s.snr_a_db - 3) < 1.5 && std::abs(s.snr_b_db) < 1.5;
  CHECK(ok);
  if (!ok || std::getenv("KP_TEST_VERBOSE"))
    std::printf("the carrier at 7 MHz: %.2f dB, the best there is %.2f; A reads %.2f, B %.2f\n", db, best_there_is(k), s.snr_a_db, s.snr_b_db);
}

// With nothing shared there is nothing to take off, and it costs nothing: the paths add up as they do by weights that
// take their noises for unrelated. (On a strong signal a little less, where noise does not show: its skirts reach the
// bins the noise is seen in.)
static void combining_adds_up_two_paths_of_unrelated_noise() {
  for (const double db : {-4., 6., 20.}) {
    const Combined r = combined({.amp = {steady(db), steady(db - 3)}, .noise = {steady(0), steady(0)}, .turn = 2}, 110);
    CHECK(r.db > r.best - (db > 10 ? 0.9 : 0.3));
  }
}

// An antenna that hears nothing of the transmitter still has the shared noise, which is taken off the other's.
static void combining_uses_an_antenna_without_a_signal() {
  // (or not even noise: a path that is silent is left out, and the other is read for what it is)
  OnAir o = on_air({.amp = {steady(6), steady(6)}, .noise = {steady(0), steady(0)}}, 80 * kBank, 125);
  std::fill(o.t.b.begin(), o.t.b.end(), cf{});
  Combiner c(40e6);
  const std::vector<cf> out = feed(c, o.t);
  const Combiner::Stats s = c.take_stats();
  CHECK(std::abs(s.snr_a_db - 5) < 1.5 && s.snr_b_db < -50 && s.b_share < 0.01 && std::abs(s.snr_c_db - s.snr_a_db) < 0.1);
  CHECK(carrier_over_rest(out, 0, o.carrier, 40 * kBank, 80 * kBank) > 5.7);
  for (const int without : {0, 1}) {
    Air k{.amp = {steady(0), steady(0)}, .noise = {steady(0), steady(0)}, .turn = 1, .shared = 0.72, .shared_turn = 2.5};
    k.amp[without] = [](size_t) { return 0.f; };
    const Combined r = combined(k, 120 + without);
    CHECK(r.db > r.best - 0.5 && r.db > (without ? r.a : r.b) + 2);
  }
}

// The noise changes from one bank to the next: another state of all of it, and 15 dB more on the path that has no signal
// (which reads as a strong signal there, against the noise that was). Within 2 ms the stream is at its best again.
static void combining_follows_a_sudden_change_of_the_noise() {
  constexpr size_t kChange = 100 * kBank, kAfter = kChange + 10 * kBank, kEnd = kChange + 50 * kBank;
  const auto from_then = [](double before, double after) {
    const Amp was = steady(before), is = steady(after);
    return [=](size_t i) { return i < kChange ? was(i) : is(i); };
  };
  const Air one_sided{.amp = {steady(0), [](size_t) { return 0.f; }}, .noise = {steady(0), from_then(0, 15)}, .shared = 0.3, .shared_turn = 1};
  const Air both{.amp = {steady(2), steady(0)}, .noise = {from_then(3, -2), from_then(0, 4)}, .turn = 1, .shared = 0.72, .shared_turn = -1.6};
  for (const Air &k : {one_sided, both}) {
    const OnAir o = on_air(k, kEnd, 130);
    Combiner c(k.fs);
    const std::vector<cf> out = feed(c, o.t);
    const double best = best_there_is(k, kChange), after = carrier_over_rest(out, 0, o.carrier, kAfter, kEnd);
    CHECK(after > best - 0.7);
    if (std::getenv("KP_TEST_VERBOSE")) std::printf("2 ms after the noise changed: %.2f dB, the best there is %.2f\n", after, best);
  }
}

// At 20 MS/s there is little room beside the carrier for the noise to be seen in, less with the stream tuned 2 MHz beside
// the channel, and a transmitter off its channel stands nearer to one side of it, into which it reaches: the stream may
// then be short of the best there is, but stays well over the better antenna.
static void combining_a_transmitter_off_its_channel_at_20() {
  for (const double off : {-3e6, 0., 3e6}) {
    const Air k{.fs = 20e6, .carrier_hz = -2e6 + off, .amp = {steady(3), steady(0)}, .noise = {steady(0), steady(0)},
                .turn = 1, .shared = 0.72, .shared_turn = -1.6};
    const OnAir o = on_air(k, 100 * kBank, 140);
    Combiner c(k.fs, -2e6);
    feed(c, o.t, 0, 60 * kBank);
    const double db = carrier_over_rest(feed(c, o.t, 60 * kBank), 60 * kBank, o.carrier, 60 * kBank, 100 * kBank);
    CHECK(db > best_there_is(k) - (off == 0 ? 0.3 : 3) && db > carrier_over_rest(o.t.a, 0, o.carrier, 60 * kBank, 100 * kBank) + 3);
    if (std::getenv("KP_TEST_VERBOSE")) std::printf("%.0f MHz off at 20 MS/s: %.2f dB, the best there is %.2f\n", off / 1e6, db, best_there_is(k));
  }
}

// On a strong signal the paths add up, however much of their noise is shared. The noise no longer shows there, but the pair
// of weights with the least of it may take most of the direct ray off as well and leave a reflection: here one of 0.3 on
// either antenna, late by 8 samples (60 m), is 12 dB under the carrier, where that pair has it at 2.
static void combining_a_strong_signal_adds_it_up() {
  const Air k{.amp = {steady(30), steady(24)}, .noise = {steady(-10), steady(-10)}, .turn = 1, .shared = 0.9, .shared_turn = 1,
              .echo = {std::polar(0.3f, 0.5f), std::polar(0.3f, 2.9f)}};
  const Combined r = combined(k, 150);
  CHECK(r.db > 9);
}

// An offset the noise has shown stays while a reflection has the signal come two samples late to one antenna, and gives way
// to another adapter's.
static void combining_keeps_an_offset_the_noise_has_shown() {
  const auto air = [](int lead, double shared) {
    return Air{.amp = {steady(0), steady(-1)}, .noise = {steady(0), steady(0)}, .turn = 1, .shared = shared, .shared_turn = 2, .lead = lead};
  };
  Combiner c(40e6);
  feed(c, on_air(air(0, 0.6), kVerdict, 170).t);
  CHECK(c.take_stats().lag == 0 && c.take_stats().lag_measured);
  c.reset(40e6, 0.0);
  feed(c, on_air(air(2, 0), kVerdict, 171).t);  // (nothing shared here: the signal alone speaks, and says 2)
  CHECK(c.take_stats().lag == 0);
  c.reset(40e6, 0.0);
  feed(c, on_air(air(6, 0), kVerdict, 172).t);
  CHECK(c.take_stats().lag == 6);
}

// Noise the paths share is in their correlation at the one lag that is right. Where the signal stands against it the two
// cancel there, and the correlation is highest a sample or two beside: the offset is taken where it is centred. (Taken
// where it is highest, one phase of the six was wrong here at either rate, and the stream 8 to 19 dB short.) And it stays
// there: measured again with the path that leads delayed, the noise has nothing left to undo.
static void combining_measures_the_offset_under_shared_noise() {
  for (const double fs : {20e6, 40e6})
    for (const int lead : {0, 1, 2, -1})
      for (int q = 0; q < 6; q++) {
        const Air k{.fs = fs, .amp = {steady(3), steady(0)}, .noise = {steady(0), steady(0)}, .turn = 0.3 + q * M_PI / 3,
                    .shared = 0.72, .shared_turn = -1.6, .lead = lead};
        const TwoPaths t = on_air(k, kVerdict, 160 + q).t;
        Combiner c(fs);
        feed(c, t);
        const Combiner::Stats first = c.take_stats();
        c.reset(fs, 0.0);
        feed(c, t);
        const Combiner::Stats again = c.take_stats();
        const bool ok = first.lag_measured && first.lag == lead && again.lag == lead;
        CHECK(ok);
        if (!ok) std::printf("%.0f MS/s, B %d ahead, phase %d: measured %d, then %d\n", fs / 1e6, lead, q, first.lag, again.lag);
      }
}

// The same of a picture (its correlation is broad: flat stretches, sync tips, porches) at 20 MS/s, where the noise is only
// seen close by either side of the carrier and an offset of a sample looks much like a small one with the noise the other
// way round. Taken so, the lag stayed a sample wrong, and the weights added the shared noise up: 39 of these 72, and
// one recording had 41 of 100 lines locked for 95 by the weights before.
static void combining_measures_the_offset_of_a_picture() {
  int wrong = 0;
  for (const int lead : {0, 1, -1})
    for (const double grey : {0.1, 0.4, 0.8})
      for (const double shared : {0.55, 0.85})
        for (int q = 0; q < 4; q++) {
          const Air k{.fs = 20e6, .carrier_hz = 2e6, .amp = {steady(3), steady(1)}, .noise = {steady(0), steady(0)},
                      .turn = 0.3 + q * M_PI / 2, .shared = shared, .shared_turn = -1.6, .lead = lead, .grey = grey};
          Combiner c(k.fs, k.carrier_hz);
          feed(c, on_air(k, kVerdict + 8 * kBank, 180 + q).t);
          wrong += c.take_stats().lag != lead;
        }
  CHECK(wrong == 0);
  if (wrong) std::printf("a picture at 20 MS/s: %d of 72 offsets measured wrong\n", wrong);
}

// The bank after the offset has changed is combined as well as any: what is known of the noise turns with the path that is
// delayed (AntennaWeights::delayed_by), with the carrier beside the stream's middle as well.
static void combining_goes_on_through_a_change_of_the_offset() {
  for (const int lead : {2, -2}) {
    const Air k{.carrier_hz = 7e6, .amp = {steady(3), steady(0)}, .noise = {steady(0), steady(0)}, .turn = 1, .shared = 0.85,
                .shared_turn = -1.6, .lead = lead};
    const OnAir o = on_air(k, kVerdict + 2 * kBank, 190);
    Combiner c(k.fs, k.carrier_hz);
    size_t at = 0;
    while (at < kVerdict && c.take_stats().lag != lead) feed(c, o.t, at, at + kBank), at += kBank;
    // (path B is late by the lead then, and A if it is the other way round)
    std::vector<cf> sent(o.carrier.size());
    for (size_t i = 0; i < sent.size(); i++) sent[i] = o.carrier[i >= 2 && lead < 0 ? i - 2 : i];
    const double db = carrier_over_rest(feed(c, o.t, at, at + kBank), at, sent, at + kBank / 8, at + kBank);
    const bool ok = at < kVerdict + kBank && c.take_stats().lag == lead && db > best_there_is(k) - 1;
    CHECK(ok);
    if (!ok || std::getenv("KP_TEST_VERBOSE"))
      std::printf("B %d ahead, the bank after that is known: %.2f dB, the best there is %.2f\n", lead, db, best_there_is(k));
  }
}

// Another adapter with another offset, whose paths share no noise to speak for it: its signal does, once the radio has said
// that an adapter was opened. (A sample or two apart, it would pass for a reflection on the last one's.)
static void combining_takes_another_adapters_offset() {
  Combiner c(40e6);
  const auto air = [](int lead, double shared) {
    return on_air({.amp = {steady(8), steady(6)}, .noise = {steady(0), steady(0)}, .turn = 1, .shared = shared, .shared_turn = 2,
                   .lead = lead}, kVerdict, 175).t;
  };
  feed(c, air(0, 0.7));
  CHECK(c.take_stats().lag == 0);
  c.new_adapter();
  c.reset(40e6, 0.0);
  feed(c, air(2, 0));
  CHECK(c.take_stats().lag == 2);
}

// Best (select): the cleaner path alone.
// How far each phase step of the output (the discriminator's reading) is from the transmitter's own: e[i] for the
// step into sample i, wrapped to +-pi (e[0] = 0).
static std::vector<double> phase_errors(const std::vector<cf> &out, const std::vector<double> &ph, size_t from) {
  std::vector<double> e(out.size());
  for (size_t i = 1; i < out.size(); i++)
    e[i] = std::remainder(std::arg(out[i] * std::conj(out[i - 1])) - (ph[from + i] - ph[from + i - 1]), 2 * M_PI);
  return e;
}

// A carrier size that goes from `from` to `to` (straight in dB) over banks [b0, b1), and stays there.
static Amp ramp(float from, float to, size_t b0, size_t b1, Amp before = nullptr) {
  return [=](size_t i) -> float {
    if (i < b0 * kBank) return before ? before(i) : from;
    const double f = std::min(1.0, static_cast<double>(i - b0 * kBank) / ((b1 - b0) * kBank));
    return static_cast<float>(from * std::pow(to / from, f));
  };
}

// Path A fades away (banks 24-32) and the stream goes over to B; A comes back (56-64), but with both clean nothing
// changes; then B fades (72-80) and it goes back to A. Each change keeps the carrier's phase running: B is A turned
// by 90 degrees (two_paths), so a change that did not turn with it would read 1.57 rad off at that sample.
static void combiner_select_takes_the_cleaner_path() {
  constexpr size_t kBanks = 96;
  const Amp a = ramp(3, 1000, 56, 64, ramp(1000, 3, 24, 32));
  const Amp b = ramp(500, 3, 72, 80);
  std::vector<double> ph;
  const TwoPaths t = two_paths(kBanks * kBank, 0, false, 21, a, b, &ph);
  Combiner c(40e6);
  c.reset(40e6, 0, true);
  CHECK(c.select());
  std::vector<cf> out;
  const auto banks = [&](size_t b0, size_t b1) {  // banks [b0, b1) through, their output kept; the numbers
    const std::vector<cf> o = feed(c, t, b0 * kBank, b1 * kBank);
    out.insert(out.end(), o.begin(), o.end());
    return c.take_stats();
  };
  Combiner::Stats s = banks(0, 24);  // both clean: A, as it starts
  CHECK(s.active == 0 && s.switches == 0 && s.b_share == 0);
  // (27 and 21 dB as sent; the estimate reads low, as when combining: 24 and 20 there)
  CHECK(s.snr_a_db > 20 && s.snr_a_db < 30 && s.snr_b_db > 17 && s.snr_b_db < 24 && s.snr_c_db == s.snr_a_db);
  s = banks(24, 34);  // A fades: over to B
  CHECK(s.active == 1 && s.switches == 1);
  s = banks(34, 54);  // on B alone, A gone
  CHECK(s.active == 1 && s.switches == 0 && s.b_share == 1 && s.snr_c_db == s.snr_b_db && s.a_fade == 1 &&
        s.rescued == 1);
  s = banks(54, 70);  // A back, both clean: stays on B
  CHECK(s.active == 1 && s.switches == 0);
  s = banks(70, kBanks);  // B fades: back to A
  CHECK(s.active == 0 && s.switches == 1);
  // The phase through every change of path (they fall on the start of a block): no step there. And on B alone, the
  // picture is the transmitter's, B's noise and all.
  const std::vector<double> e = phase_errors(out, ph, 0);
  double worst = 0;
  for (size_t i = Combiner::kBlock; i < e.size(); i += Combiner::kBlock) worst = std::max(worst, std::abs(e[i]));
  CHECK(worst < 0.8);
  double sq = 0;
  for (size_t i = 36 * kBank; i < 54 * kBank; i++) sq += e[i] * e[i];
  CHECK(std::sqrt(sq / (18 * kBank)) < 0.15);
}

// Path B early by 6 samples: in select mode too the combiner measures that and delays B, so that on B the picture
// is where it is on A (B as it came would read the transmitter's phase 6 samples on).
static void combiner_select_lines_the_paths_up() {
  std::vector<double> ph;
  const TwoPaths t = two_paths(kVerdict + 24 * kBank, 6, false, 22, ramp(1000, 3, 64, 72), nullptr, &ph);
  Combiner c(40e6);
  c.reset(40e6, 0, true);
  feed(c, t, 0, kVerdict);
  Combiner::Stats s = c.take_stats();
  CHECK(s.lag == 6 && s.lag_measured && s.active == 0);
  const std::vector<cf> out = feed(c, t, kVerdict, kVerdict + 24 * kBank);
  s = c.take_stats();
  CHECK(s.active == 1 && s.switches == 1);
  const std::vector<double> e = phase_errors(out, ph, kVerdict);
  double sq = 0;
  for (size_t i = 12 * kBank; i < out.size(); i++) sq += e[i] * e[i];
  CHECK(std::sqrt(sq / (out.size() - 12 * kBank)) < 0.15);
}

// Select is the combiner's own setting: a reset() that does not say keeps it, and one that does keeps the offsets
// measured as any reset() does.
static void combiner_select_is_kept_over_a_reset() {
  Combiner c(40e6);
  CHECK(!c.select());
  feed(c, two_paths(kVerdict, 6, false, 6));
  CHECK(c.take_stats().lag == 6);
  c.reset(40e6, 0, true);
  Combiner::Stats s = c.take_stats();
  CHECK(c.select() && s.lag == 6 && s.lag_measured && s.active == 0);
  c.reset(20e6, 0.0);
  CHECK(c.select() && c.take_stats().lag == 0);
  c.reset(40e6, 0.0);
  CHECK(c.select() && c.take_stats().lag == 6);
  c.reset(40e6, 0, false);
  CHECK(!c.select() && c.take_stats().lag == 6);
}

// The two paths as the radio's banks have them (la_word), the samples made the whole numbers the ADC gives.
static std::vector<uint64_t> words_of(TwoPaths &t) {
  std::vector<uint64_t> w(t.a.size());
  const auto whole = [](float v) { return std::clamp(std::round(v), -2048.f, 2047.f); };
  for (size_t i = 0; i < w.size(); i++) {
    int16_t x[2][2];  // (.cs16's: << 4)
    for (int p = 0; p < 2; p++) {
      cf &v = p ? t.b[i] : t.a[i];
      v = cf(whole(v.real()), whole(v.imag()));
      x[p][0] = static_cast<int16_t>(v.real() * 16), x[p][1] = static_cast<int16_t>(v.imag() * 16);
    }
    w[i] = la_word(x[0], x[1]);
  }
  return w;
}
static const uint8_t *bytes(const uint64_t *w) { return reinterpret_cast<const uint8_t *>(w); }

// Fetching its paths from a bank's words a block at a time, the combiner makes the stream it makes of them laid out, to
// the bit: with the paths in step and apart either way (the leading one delayed across blocks and calls), combining and
// in select mode, over calls of a bank and of odd lengths down to a sample, and across a cut().
static void combiner_fetching_its_paths_makes_the_same_stream() {
  static constexpr size_t kSizes[] = {kBank, kBank, 5000, 1, 1000, 37, kBank, 8, 1029, 3, 11, kBank};
  for (const int lead : {0, 5, -2})
    for (const bool select : {false, true}) {
      TwoPaths t = two_paths(kVerdict + 40 * kBank, lead, false, 40 + lead);
      const std::vector<uint64_t> w = words_of(t);
      Combiner laid(40e6), fetching(40e6);
      laid.reset(40e6, 0, select);
      fetching.reset(40e6, 0, select);
      std::vector<cf> a(kBank);
      IqBlock out;
      bool same = true;
      size_t call = 0;
      for (size_t at = 0; at + kBank <= t.a.size(); call++) {
        // whole banks until the offset is measured, then all sizes; a hole in the stream now and then
        const size_t n = at < kVerdict + kBank ? kBank : kSizes[call % std::size(kSizes)];
        if (call % 29 == 28) {
          laid.cut();
          fetching.cut();
          at += kBank / 2;
          if (at + kBank > t.a.size()) break;
        }
        std::copy(t.a.begin() + at, t.a.begin() + at + n, a.begin());
        laid.process(a.data(), t.b.data() + at, n);
        BankPaths paths(bytes(&w[at]), n);
        fetching.process(paths, n, false, out);
        same = same && !out.half && out.size() == n && std::memcmp(a.data(), out.iq.data(), n * sizeof(cf)) == 0;
        at += n;
      }
      CHECK(same);
      const Combiner::Stats sl = laid.take_stats(), sf = fetching.take_stats();
      CHECK(sl.lag == lead && sf.lag == lead && sf.lag_measured);
      CHECK(sl.snr_c_db == sf.snr_c_db && sl.b_share == sf.b_share && sl.coherence == sf.coherence);
    }
}

// A bank's words as its two paths (BankPaths): each path's samples as la_iq reads them, whatever is in the words' top
// 16 bits, one path as floats and both as integers; and what the gain's watch reads of them, every kStride-th sample
// once, whatever is fetched twice or not at all: the sums of the bank looked through at once, to the last bit.
static void a_banks_words_as_its_two_paths() {
  std::mt19937_64 rng(5);
  std::vector<uint64_t> w(kBank);
  for (uint64_t &x : w) x = rng();
  const int16_t least[2] = {-32768, -32768}, most[2] = {32752, 32752};  // (12 bits, << 4)
  w[8] = la_word(least, most), w[17] = la_word(most, least), w[40] = 0, w[80] = ~uint64_t(0);
  std::vector<cf> path[2];
  LevelReading::Looked want[2];
  for (int p = 0; p < 2; p++) {
    for (const uint64_t x : w) {
      int16_t iq[2];
      la_iq(x, p, iq);
      path[p].push_back(cf(iq[0] / 16, iq[1] / 16));
    }
    LevelReading::look(path[p].data(), kBank, want[p]);
  }
  const auto read_right = [&](BankPaths &b) {
    bool ok = true;
    for (int p = 0; p < 2; p++) {
      const LevelReading::Looked &l = b.looked(p);
      ok = ok && l.n == want[p].n && l.s1r == want[p].s1r && l.s1i == want[p].s1i && l.s2 == want[p].s2;
    }
    return ok;
  };
  std::vector<cf> out(kBank);
  BankPaths floats(bytes(w.data()), kBank);
  floats.fetch(1, 12, 1024, out.data());
  CHECK(std::equal(out.begin(), out.begin() + 1024, path[1].begin() + 12));
  floats.fetch(0, 0, kBank, out.data());
  CHECK(out == path[0]);
  CHECK(read_right(floats));
  BankPaths ints(bytes(w.data()), kBank);
  ints.fetch(0, 0, 1048, out.data());  // (as the combiner's look for the time offset does, ahead of the blocks)
  std::vector<int16_t> x[4];
  for (auto &v : x) v.resize(kBank);
  for (size_t at = 0; at < kBank; at += Combiner::kBlock) {
    int16_t *const to[4] = {&x[0][at], &x[1][at], &x[2][at], &x[3][at]};
    ints.fetch_both(at, Combiner::kBlock, to);
  }
  bool same = true;
  for (size_t i = 0; i < kBank; i++)
    same = same && cf(x[0][i], x[1][i]) == path[0][i] && cf(x[2][i], x[3][i]) == path[1][i];
  CHECK(same);
  CHECK(read_right(ints));
}

// The tests below are of combining in 16-bit floats, which only an arm64 core that has them does.
static bool counts_in_halves() {
  if (half::cpu_has_fp16()) return true;
  std::printf("combining in 16-bit floats: not tested, this core has none\n");
  return false;
}
static cf sample_of(const IqBlock &x, size_t i) {
#if defined(__aarch64__)
  if (x.half) return cf(half::to32(x.r[i]), half::to32(x.i[i]));
#endif
  return x.iq[i];
}

// Combining in 16-bit floats (an arm64 core that has them) makes the stream combining in 32-bit floats makes, but for
// each sample's rounding: 60 dB under the stream and more in the middle block and 58 in any (66 and 62 as measured). The
// weights are the same, worked out in 32-bit floats either way. Of strong paths, weak ones, paths that jump up and down
// 40 dB, a carrier past the ADC's range, and with one path or both silent; the paths in step and apart either way; calls of a bank and of less; across a cut();
// and with every fifth call made the 32-bit way, as the radio's are when something wants the paths laid out.
static void combining_in_16_bit_floats_makes_the_32_bit_stream() {
  if (!counts_in_halves()) return;
  const auto jumps = [](size_t i) { return i / 3000 % 3 ? 10.f : 1000.f; };
  const auto flat = [](float v) { return [v](size_t) { return v; }; };
  struct Case {
    const char *name;
    int lead;
    Amp a, b;
    bool silent_a, silent_b;
  };
  const Case cases[] = {{"strong", 0, nullptr, nullptr, false, false},
                        {"B ahead", 5, nullptr, nullptr, false, false},
                        {"A ahead", -2, nullptr, nullptr, false, false},
                        {"weak", 0, flat(40), flat(30), false, false},
                        {"jumping", 0, jumps, flat(200), false, false},
                        {"past the range", 0, flat(3000), flat(2500), false, false},
                        {"B silent", 0, nullptr, nullptr, false, true},
                        {"both silent", 0, nullptr, nullptr, true, true}};
  static constexpr size_t kSizes[] = {kBank, kBank, 5000, 8, 1000, 1032, kBank, 16, 2048};
  for (const Case &k : cases) {
    TwoPaths t = two_paths(kVerdict + 40 * kBank, k.lead, false, 60 + k.lead, k.a, k.b);
    if (k.silent_a) std::fill(t.a.begin(), t.a.end(), cf{});
    if (k.silent_b) std::fill(t.b.begin(), t.b.end(), cf{});
    const std::vector<uint64_t> w = words_of(t);
    Combiner c32(40e6), c16(40e6), turns(40e6);
    IqBlock x, y;
    std::vector<double> under, under_turns;
    bool finite = true, kinds = true;
    size_t call = 0;
    for (size_t at = 0; at + kBank <= w.size(); call++) {
      const size_t n = at < kVerdict + kBank ? kBank : kSizes[call % std::size(kSizes)];
      if (call % 29 == 28) {
        for (Combiner *c : {&c32, &c16, &turns}) c->cut();
        at += kBank / 2;
        if (at + kBank > w.size()) break;
      }
      const auto run = [&](Combiner &c, bool halves, IqBlock &to) {
        BankPaths p(bytes(&w[at]), n);
        c.process(p, n, halves, to);
        kinds = kinds && to.half == halves && to.size() == n;
      };
      run(c32, false, x);
      const auto held = [&](std::vector<double> &to) {  // y against x, a block at a time
        for (size_t b = 0; b < n; b += Combiner::kBlock) {
          double e = 0, s = 0;
          for (size_t j = b; j < std::min(n, b + Combiner::kBlock); j++) {
            const cf v = sample_of(y, j);
            e += std::norm(v - x.iq[j]), s += std::norm(x.iq[j]);
            finite = finite && std::abs(v) < 1e5f;
          }
          to.push_back(e > 0 ? 10 * std::log10(s / e) : 200);
        }
      };
      run(c16, true, y);
      held(under);
      run(turns, call % 5 != 4, y);
      held(under_turns);
      at += n;
    }
    const Combiner::Stats a = c32.take_stats();
    for (auto [c, u] : {std::pair(&c16, &under), std::pair(&turns, &under_turns)}) {
      std::sort(u->begin(), u->end());
      const double middle = (*u)[u->size() / 2], worst = (*u)[0];
      const Combiner::Stats b = c->take_stats();
      const bool ok = finite && kinds && ((middle >= 60 && worst >= 58) || (k.silent_a && k.silent_b)) && a.lag == b.lag &&
                      a.lag_measured == b.lag_measured && std::abs(a.snr_a_db - b.snr_a_db) < 0.2 &&
                      std::abs(a.snr_b_db - b.snr_b_db) < 0.2 && std::abs(a.b_share - b.b_share) < 0.005 &&
                      std::abs(a.coherence - b.coherence) < 0.001;
      CHECK(ok);
      if (!ok || std::getenv("KP_TEST_VERBOSE"))
        std::printf("combining in 16-bit floats, %s%s: middle block %.1f dB under the stream, worst %.1f; SNR A %.2f "
                    "(%.2f) B %.2f (%.2f), share %.4f (%.4f), lag %d (%d)\n",
                    k.name, c == &turns ? ", by turns" : "", middle, worst, b.snr_a_db, a.snr_a_db, b.snr_b_db,
                    a.snr_b_db, b.b_share, a.b_share, b.lag, a.lag);
    }
    if (!k.silent_a) CHECK(a.lag == k.lead || k.silent_b);
  }
}

// A strong carrier that stands near the stream's centre for its last blocks (the DC then has it, not the adapter's line
// alone) and is gone from one block to the next: what is left of the DC is hundreds of times the noise, block after
// block, and moves with the weights. The stream comes through that, and once the carrier is back both paths read as the
// 32-bit combiner has them.
static void combining_in_16_bit_floats_after_a_strong_carrier_is_gone() {
  if (!counts_in_halves()) return;
  // the carrier goes at kGone and is back at kBack; the numbers are read from kRead on, the estimates settled again
  constexpr size_t kGone = 24 * kBank, kBack = 48 * kBank, kRead = 64 * kBank, kEnd = 76 * kBank;
  for (const double hz : {10e3, 3e3, 0.0})
    for (const float size_b : {500.f, 1000.f}) {
      std::mt19937 rng(7);
      std::normal_distribution<float> nd(0.f, 3.f);
      TwoPaths t;
      double ph = 0.3;
      for (size_t i = 0; i < kEnd; i++) {
        ph += 2 * M_PI * (i >= kGone - 2 * Combiner::kBlock && i < kGone ? hz : 3e6) / 40e6;
        const bool on = i < kGone || i >= kBack;
        const cf c = on ? cf(static_cast<float>(std::cos(ph)), static_cast<float>(std::sin(ph))) : cf{};
        t.a.push_back(1000.f * c + cf(10 + nd(rng), -8 + nd(rng)));
        t.b.push_back(size_b * c * cf(0.6f, 0.8f) + cf(10 + nd(rng), 9 + nd(rng)));
      }
      const std::vector<uint64_t> w = words_of(t);
      Combiner c32(40e6), c16(40e6);
      IqBlock x, y;
      bool finite = true;
      for (size_t at = 0; at < kEnd; at += kBank) {
        if (at == kRead) c32.take_stats(), c16.take_stats();
        BankPaths p32(bytes(&w[at]), kBank), p16(bytes(&w[at]), kBank);
        c32.process(p32, kBank, false, x);
        c16.process(p16, kBank, true, y);
        for (size_t i = 0; i < kBank; i++) finite = finite && std::abs(sample_of(y, i)) < 1e5f;
      }
      const Combiner::Stats a = c32.take_stats(), b = c16.take_stats();
      const bool ok = finite && a.snr_a_db > 20 && a.snr_b_db > 20 && std::abs(a.snr_a_db - b.snr_a_db) < 0.2 &&
                      std::abs(a.snr_b_db - b.snr_b_db) < 0.2 && std::abs(a.b_share - b.b_share) < 0.01;
      CHECK(ok);
      if (!ok || std::getenv("KP_TEST_VERBOSE"))
        std::printf("a carrier at %.0f kHz gone, B of %.0f: SNR A %.2f (%.2f) B %.2f (%.2f), share %.4f (%.4f)\n", hz / 1e3,
                    static_cast<double>(size_b), b.snr_a_db, a.snr_a_db, b.snr_b_db, a.snr_b_db, b.b_share, a.b_share);
    }
}

// Select mode's stream of a path it has not turned is the path less its DC and nothing else done to it; that is
// the turning by 1 to the bit, but for a sample of -0, which only a path with a DC of 0 can have: a silent path of
// such samples still comes out as the turning leaves it, +0 and -0.
static void combiner_select_unturned_is_the_turned_to_the_bit() {
  Combiner c(40e6);
  c.reset(40e6, 0, true);
  std::vector<cf> a(kBank, cf(-0.f, -0.f));
  const std::vector<cf> b(kBank, cf(0.f, 0.f));
  c.process(a.data(), b.data(), kBank);
  CHECK(a[0] == cf(0, 0) && !std::signbit(a[0].real()) && std::signbit(a[0].imag()));
  CHECK(a[kBank - 1] == cf(0, 0) && !std::signbit(a[kBank - 1].real()) && std::signbit(a[kBank - 1].imag()));
  // ... and a path with a DC line comes out less one DC over each block, nothing else done to it
  const TwoPaths t = two_paths(8 * kBank, 0, false, 77);
  Combiner d(40e6);
  d.reset(40e6, 0, true);
  std::vector<cf> x(kBank);
  bool flat = true;
  for (size_t at = 0; at + kBank <= t.a.size(); at += kBank) {
    for (size_t i = 0; i < kBank; i++) x[i] = t.a[at + i] + cf(40, -25);
    const std::vector<cf> in = x;
    d.process(x.data(), t.b.data() + at, kBank);
    for (size_t i = 0; i < kBank; i++) {
      const cf dc = in[i - i % Combiner::kBlock] - x[i - i % Combiner::kBlock];
      flat = flat && std::abs(in[i] - x[i] - dc) < 1e-3f;
    }
  }
  CHECK(flat && d.take_stats().active == 0);
}

// kp_combiner_tests --time: what the combiner costs a sample, combining and in select mode.
static void time_combiner() {
  TwoPaths t = two_paths(128 * kBank, 0, false, 23);
  for (const bool select : {false, true}) {
    Combiner c(40e6);
    c.reset(40e6, 0, select);
    std::vector<cf> a(kBank);
    double best = 1e9;
    for (int round = 0; round < 5; round++) {
      const auto t0 = std::chrono::steady_clock::now();
      for (size_t at = 0; at + kBank <= t.a.size(); at += kBank) {
        std::copy(t.a.begin() + at, t.a.begin() + at + kBank, a.begin());
        c.process(a.data(), t.b.data() + at, kBank);
      }
      best = std::min(best, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    }
    std::printf("combiner %-8s %.2f ns a sample (copy included), %.1f %% of a core at 40 MS/s\n",
                select ? "select" : "combine", best / t.a.size() * 1e9, best / t.a.size() * 40e6 * 100);
  }
  // from the radio's words, as its watch has them: into 32-bit floats and into 16-bit ones
  const std::vector<uint64_t> w = words_of(t);
  for (const bool halves : {false, true}) {
    if (halves && !half::cpu_has_fp16()) break;
    Combiner c(40e6);
    IqBlock out;
    double best = 1e9;
    for (int round = 0; round < 5; round++) {
      const auto t0 = std::chrono::steady_clock::now();
      for (size_t at = 0; at + kBank <= w.size(); at += kBank) {
        BankPaths p(bytes(&w[at]), kBank);
        c.process(p, kBank, halves, out);
      }
      best = std::min(best, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    }
    std::printf("combiner combine, words to %s floats %.2f ns a sample, %.1f %% of a core at 40 MS/s\n",
                halves ? "16-bit" : "32-bit", best / w.size() * 1e9, best / w.size() * 40e6 * 100);
  }
}

int main(int argc, char **argv) {
  if (argc > 1 && std::strcmp(argv[1], "--time") == 0) {
    time_combiner();
    return 0;
  }
  static const TestCase cases[] = {
      KP_CASE(combiner_starts_with_no_offset),
      KP_CASE(combiner_measures_the_offset),
      KP_CASE(combiner_flat_picture_keeps_what_it_has),
      KP_CASE(combiner_keeps_a_measured_offset_per_rate),
      KP_CASE(combiner_first_verdict_is_not_held_to_the_start),
      KP_CASE(combiner_on_a_weak_signal_uses_the_path_with_the_carrier),
      KP_CASE(combining_takes_off_the_noise_both_paths_share),
      KP_CASE(combining_a_carrier_beside_the_middle),
      KP_CASE(combining_adds_up_two_paths_of_unrelated_noise),
      KP_CASE(combining_uses_an_antenna_without_a_signal),
      KP_CASE(combining_follows_a_sudden_change_of_the_noise),
      KP_CASE(combining_a_transmitter_off_its_channel_at_20),
      KP_CASE(combining_a_strong_signal_adds_it_up),
      KP_CASE(combining_keeps_an_offset_the_noise_has_shown),
      KP_CASE(combining_measures_the_offset_under_shared_noise),
      KP_CASE(combining_measures_the_offset_of_a_picture),
      KP_CASE(combining_goes_on_through_a_change_of_the_offset),
      KP_CASE(combining_takes_another_adapters_offset),
      KP_CASE(combiner_select_takes_the_cleaner_path),
      KP_CASE(combiner_select_lines_the_paths_up),
      KP_CASE(combiner_select_is_kept_over_a_reset),
      KP_CASE(combiner_fetching_its_paths_makes_the_same_stream),
      KP_CASE(a_banks_words_as_its_two_paths),
      KP_CASE(combining_in_16_bit_floats_makes_the_32_bit_stream),
      KP_CASE(combining_in_16_bit_floats_after_a_strong_carrier_is_gone),
      KP_CASE(combiner_select_unturned_is_the_turned_to_the_bit),
  };
  run_cases(cases, argc, argv);
  std::fprintf(stderr, "kp_combiner_tests: %d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
