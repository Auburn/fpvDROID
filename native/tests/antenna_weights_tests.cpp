// kp_antenna_weights_tests: the two-antenna combiner's weights where part of the antennas' noise is one and the same noise
// (dsp/antenna_weights.h), and the time offset read off that noise: through the combiner, against the best that two weights
// can do (ctest: "antenna_weights", an entry a case). KP_TEST_VERBOSE: every case's numbers.
//   kp_antenna_weights_tests NAME...   those cases alone (cases.h)
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

#include "cases.h"
#include "combiner_tests.h"

// Two antennas on noise that is partly the same noise (antenna_weights.h), on a stream at `fs` with the carrier (FM-like,
// as two_paths) at carrier_hz. The powers are over the whole of the stream; amp[p](i): path p's carrier at sample i, turn:
// B's phase against A's; noise[p](i): the size of its noise; shared: the noises' coherence, at the phase shared_turn. lead:
// path B is so many samples ahead (a part of one too), signal and shared noise alike. echo[p]: a reflection on path p, kEchoLate samples after
// the direct ray and this large against it. grey: not that wandering carrier but a picture's lines, sync, porch and a flat
// picture this bright (0 black, 1 white) with a little detail.
struct Air {
  double fs = 40e6, carrier_hz = 0;
  Amp amp[2], noise[2];
  double turn = 0, shared = 0, shared_turn = 0;
  double lead = 0;
  cf echo[2] = {};
  double grey = -1;
};
constexpr size_t kEchoLate = 8;
struct OnAir {
  TwoPaths t;
  std::vector<cf> carrier;  // as sent, unit size
};
// x between its samples: `past` (under 1) of one past sample i.
static cf between(const std::vector<cf> &x, size_t i, double past) {
  if (past == 0) return x[i];
  static constexpr int kReach = 16;
  static std::vector<float> taps;
  static double taps_past = 0;
  if (taps_past != past) {
    taps.clear(), taps_past = past;
    for (int j = 1 - kReach; j <= kReach; j++) {
      const double t = M_PI * (j - past);
      taps.push_back(static_cast<float>(std::sin(t) / t * (0.5 + 0.5 * std::cos(t / (kReach + 0.5)))));
    }
  }
  cf y{};
  for (int j = 0; j < 2 * kReach; j++) y += taps[j] * x[i + j + 1 - kReach];
  return y;
}
static OnAir on_air(const Air &k, size_t n, unsigned seed) {
  std::mt19937 rng(seed);
  std::normal_distribution<float> nd(0.f, std::sqrt(0.5f));  // (a complex sample of power 1)
  const int whole = static_cast<int>(std::floor(k.lead));
  const double part = k.lead - whole;
  const size_t pad = static_cast<size_t>(std::abs(whole)) + kEchoLate + 17;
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
    const size_t at = pad + i, ahead = at + static_cast<size_t>(static_cast<int64_t>(whole));
    const cf na = c * z[at] + own * cf(nd(rng), nd(rng)), nb = c * shared_turn * between(z, ahead, part) + own * cf(nd(rng), nd(rng));
    o.t.a.push_back(k.amp[0](i) * (s[at] + k.echo[0] * s[at - kEchoLate]) + k.noise[0](i) * na);
    o.t.b.push_back(k.amp[1](i) * turn * (between(s, ahead, part) + k.echo[1] * s[ahead - kEchoLate]) + k.noise[1](i) * nb);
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
  Combiner c({k.fs, k.carrier_hz});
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
  Combiner c({k.fs, k.carrier_hz});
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
  // (or not even noise: a path that is silent is left out, and the other reads as it does beside one that is not)
  OnAir o = on_air({.amp = {steady(6), steady(6)}, .noise = {steady(0), steady(0)}}, 80 * kBank, 125);
  Combiner beside({40e6, 0}), c({40e6, 0});
  feed(beside, o.t);
  std::fill(o.t.b.begin(), o.t.b.end(), cf{});
  const std::vector<cf> out = feed(c, o.t);
  const Combiner::Stats s = c.take_stats();
  CHECK(std::abs(s.snr_a_db - beside.take_stats().snr_a_db) < 0.3 && s.snr_b_db < -30 && s.b_share < 0.01 &&
        std::abs(s.snr_c_db - s.snr_a_db) < 0.1);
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
    Combiner c({k.fs, 0});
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
    Combiner c({k.fs, -2e6});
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
  const auto air = [](double lead, double shared) {
    return Air{.amp = {steady(0), steady(-1)}, .noise = {steady(0), steady(0)}, .turn = 1, .shared = shared, .shared_turn = 2, .lead = lead};
  };
  Combiner c({40e6, 0});
  feed(c, on_air(air(0, 0.6), kVerdict, 170).t);
  CHECK(c.take_stats().lag == 0 && c.take_stats().lag_measured);
  c.reset({40e6, 0});
  feed(c, on_air(air(2, 0), kVerdict, 171).t);  // (nothing shared here: the signal alone speaks, and says 2)
  CHECK(c.take_stats().lag == 0);
  c.reset({40e6, 0});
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
                    .shared = 0.72, .shared_turn = -1.6, .lead = static_cast<double>(lead)};
        const TwoPaths t = on_air(k, kVerdict, 160 + q).t;
        Combiner c({fs, 0});
        feed(c, t);
        const Combiner::Stats first = c.take_stats();
        c.reset({fs, 0});
        feed(c, t);
        const Combiner::Stats again = c.take_stats();
        const bool ok = first.lag_measured && first.lag == lead && again.lag == lead;
        CHECK(ok);
        if (!ok) std::printf("%.0f MS/s, B %d ahead, phase %d: measured %d, then %d\n", fs / 1e6, lead, q, first.lag, again.lag);
      }
}

// An offset that is no whole number of samples: the nearest one is taken, as the noise has it, though the signal's correlation
// may be highest at the other.
static void combining_takes_the_nearest_sample_to_an_offset() {
  for (const double lead : {0.3, 0.7, -0.7, 5.84})
    for (const double turn : {0.5, 2.6}) {
      const Air k{.carrier_hz = 7e6, .amp = {steady(3), steady(1)}, .noise = {steady(0), steady(0)}, .turn = turn, .shared = 0.7,
                  .shared_turn = -1.6, .lead = lead, .grey = 0.4};
      Combiner c({k.fs, k.carrier_hz});
      feed(c, on_air(k, kVerdict, 165).t);
      const Combiner::Stats s = c.take_stats();
      const bool ok = s.lag_measured && s.lag == std::lround(lead);
      CHECK(ok);
      if (!ok) std::printf("B %.2f samples ahead, phase %.1f: measured %d\n", lead, turn, s.lag);
    }
}

// The offset of a picture (its correlation is broad: flat stretches, sync tips, porches) at 20 MS/s, where the noise is only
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
                      .turn = 0.3 + q * M_PI / 2, .shared = shared, .shared_turn = -1.6, .lead = static_cast<double>(lead), .grey = grey};
          Combiner c({k.fs, k.carrier_hz});
          feed(c, on_air(k, kVerdict + 8 * kBank, 180 + q).t);
          wrong += c.take_stats().lag != lead;
        }
  CHECK(wrong == 0);
  if (wrong) std::printf("a picture at 20 MS/s: %d of 72 offsets measured wrong\n", wrong);
}

// The bank in which the offset changes is combined as well as any: what is known of the noise turns with the path that is
// delayed (AntennaWeights::delayed_by), with the carrier beside the stream's middle as well.
static void combining_goes_on_through_a_change_of_the_offset() {
  for (const int lead : {2, -2}) {
    const Air k{.carrier_hz = 7e6, .amp = {steady(3), steady(0)}, .noise = {steady(0), steady(0)}, .turn = 1, .shared = 0.85,
                .shared_turn = -1.6, .lead = static_cast<double>(lead)};
    const OnAir o = on_air(k, kVerdict + 2 * kBank, 190);
    Combiner c({k.fs, k.carrier_hz});
    std::vector<cf> out;
    size_t next = 0;
    while (next < o.t.a.size() && c.take_stats().lag != lead) out = feed(c, o.t, next, next + kBank), next += kBank;
    const size_t at = next - kBank;  // (where that bank starts)
    // (path B is late by the lead then, and A if it is the other way round)
    std::vector<cf> sent(o.carrier.size());
    for (size_t i = 0; i < sent.size(); i++) sent[i] = o.carrier[i >= 2 && lead < 0 ? i - 2 : i];
    const double db = carrier_over_rest(out, at, sent, at, at + kBank);
    const bool ok = c.take_stats().lag == lead && db > best_there_is(k) - 1;
    CHECK(ok);
    if (!ok || std::getenv("KP_TEST_VERBOSE"))
      std::printf("B %d ahead, the bank in which that is found: %.2f dB, the best there is %.2f\n", lead, db, best_there_is(k));
  }
}

// Banks with holes (BankHoles, noise in them) teach the combiner nothing: what came of them, and the banks after them, are
// combined as well as in a stream without. (With the noise in the holes taken for the paths' own they were 0.27 dB short on
// the mean.)
static void combining_learns_nothing_from_a_banks_holes() {
  // (two antennas that hear the transmitter alike, one with ten times the noise: in the holes they are alike)
  const Air k{.carrier_hz = 7e6, .amp = {steady(15), steady(15)}, .noise = {steady(0), steady(10)}, .turn = 1, .shared = 0.5,
              .shared_turn = -1.6};
  constexpr size_t kFrom = 60, kBanks = 120, kEvery = 6;
  const OnAir o = on_air(k, kBanks * kBank, 195);
  Combiner whole({k.fs, k.carrier_hz}), holed({k.fs, k.carrier_hz});
  double short_of = 0, worst = 0;
  size_t banks = 0;
  uint32_t seed = 1;
  for (size_t i = 0; i < kBanks; i++) {
    const auto bank = [&](const std::vector<cf> &x) { return std::vector<cf>(x.begin() + i * kBank, x.begin() + (i + 1) * kBank); };
    std::vector<cf> a = bank(o.t.a), b = bank(o.t.b), c = a, d = b;
    whole.process(a.data(), b.data(), kBank);
    const BankHoles holes = i >= kFrom && i % kEvery == 0 ? BankHoles::pattern(i / kEvery) : BankHoles{};
    if (holes) noise_in_holes(c.data(), holes, seed), noise_in_holes(d.data(), holes, seed);
    holed.process(c.data(), d.data(), kBank, holes);
    if (i <= kFrom || holes) continue;
    const auto db = [&](const std::vector<cf> &x) { return carrier_over_rest(x, i * kBank, o.carrier, i * kBank, (i + 1) * kBank); };
    const double less = db(a) - db(c);
    short_of += less, worst = std::max(worst, less), banks++;
  }
  short_of /= static_cast<double>(banks);
  CHECK(short_of < 0.02 && worst < 0.2);
  if (std::getenv("KP_TEST_VERBOSE")) std::printf("after a bank with holes: %.3f dB short of the stream without, %.3f at worst\n", short_of, worst);
}

// Another adapter with another offset, whose paths share no noise to speak for it: its signal does, once the radio has said
// that an adapter was opened. (A sample or two apart, it would pass for a reflection on the last one's.)
static void combining_takes_another_adapters_offset() {
  Combiner c({40e6, 0});
  const auto air = [](double lead, double shared) {
    return on_air({.amp = {steady(8), steady(6)}, .noise = {steady(0), steady(0)}, .turn = 1, .shared = shared, .shared_turn = 2,
                   .lead = lead}, kVerdict, 175).t;
  };
  feed(c, air(0, 0.7));
  CHECK(c.take_stats().lag == 0);
  c.new_adapter();
  c.reset({40e6, 0});
  feed(c, air(2, 0));
  CHECK(c.take_stats().lag == 2);
}

// What the weights go by (antenna_look.h): each bin asked for, in the band or a group, has what a plain DFT of the block's
// stretches (Hann window) has at that frequency, the adapter's lines taken off them; from a bank's words in 16-bit floats
// too, on a core that has them.
static void a_look_has_the_bins_of_a_dft() {
  using namespace antenna_look;
  std::mt19937 rng(7);
  std::normal_distribution<float> nd(0, 300);
  std::vector<uint64_t> words;
  for (size_t i = 0; i < Combiner::kBlock; i++) words.push_back(word_of(cf(nd(rng), nd(rng)), cf(nd(rng), nd(rng))));
  const auto *const w = reinterpret_cast<const uint8_t *>(words.data());
  std::vector<cf> x[2];
  for (int p = 0; p < 2; p++) x[p].resize(words.size()), unpack_path(p, w, words.size(), x[p].data());
  AdapterLines::Places lines[2];
  for (AdapterLines::Places &path : lines)
    for (size_t i = 0; i < AdapterLines::kPlaces; i++) path.re[i] = nd(rng), path.im[i] = nd(rng);
  constexpr int kHalf = static_cast<int>(kPoints) / 2, kBand = -3;
  Bins bins;
  for (int k = -kHalf; k < kHalf; k++) bins.groups.push_back(place_of(k));
  bins.band = {place_of(kBand)};
  const auto check = [&](const std::vector<v4f> &got, double within) {
    for (int k = -kHalf; k < kHalf; k++) {
      double aa = 0, bb = 0;
      std::complex<double> ab{};
      for (size_t s = 0; s < kStretches; s++) {
        const size_t at = stretch_at(s, words.size());
        std::complex<double> y[2];
        for (size_t i = 0; i < kPoints; i++) {
          const double turn = 2 * M_PI * static_cast<double>(i) / kPoints;
          for (int p = 0; p < 2; p++)
            y[p] += (0.5 - 0.5 * std::cos(turn)) * std::polar(1., -turn * k) * std::complex<double>(x[p][at + i] - lines[p].at(at + i));
        }
        aa += std::norm(y[0]), bb += std::norm(y[1]), ab += y[0] * std::conj(y[1]);
      }
      const double want[4] = {aa, bb, ab.real(), ab.imag()};
      double off = 0;
      for (int j = 0; j < 4; j++) {
        off = std::max(off, std::abs(got[static_cast<size_t>(1 + k + kHalf)][j] - want[j]));
        if (k == kBand) off = std::max(off, std::abs(got[0][j] - want[j]));
      }
      CHECK(off < within * (aa + bb));
    }
  };
  std::vector<v4f> got(1 + bins.groups.size());
  look(x[0].data(), x[1].data(), words.size(), lines[0], lines[1], bins, got.data());
  check(got, 1e-5);
#if defined(__aarch64__)
  if (!half::cpu_has_fp16()) return;
  look(w, w, words.size(), lines[0], lines[1], bins, got.data());
  check(got, 0.01);
#endif
}

int main(int argc, char **argv) {
  static const TestCase cases[] = {
      KP_CASE(combining_takes_off_the_noise_both_paths_share),
      KP_CASE(combining_a_carrier_beside_the_middle),
      KP_CASE(combining_adds_up_two_paths_of_unrelated_noise),
      KP_CASE(combining_uses_an_antenna_without_a_signal),
      KP_CASE(combining_follows_a_sudden_change_of_the_noise),
      KP_CASE(combining_a_transmitter_off_its_channel_at_20),
      KP_CASE(combining_a_strong_signal_adds_it_up),
      KP_CASE(combining_keeps_an_offset_the_noise_has_shown),
      KP_CASE(combining_measures_the_offset_under_shared_noise),
      KP_CASE(combining_takes_the_nearest_sample_to_an_offset),
      KP_CASE(combining_measures_the_offset_of_a_picture),
      KP_CASE(combining_goes_on_through_a_change_of_the_offset),
      KP_CASE(combining_takes_another_adapters_offset),
      KP_CASE(combining_learns_nothing_from_a_banks_holes),
      KP_CASE(a_look_has_the_bins_of_a_dft),
  };
  run_cases(cases, argc, argv);
  std::fprintf(stderr, "kp_antenna_weights_tests: %d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
