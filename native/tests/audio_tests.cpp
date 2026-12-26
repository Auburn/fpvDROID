// kp_audio_tests: a VTX's sound (dsp/audio.h) from IQ made here: a picture-like composite with or without a sound
// subcarrier in it, at 20 MS/s. Synthetic only: no real VTX's subcarrier level, deviation or pre-emphasis is in it.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "audio.h"
#include "video.h"
#include "cases.h"

using namespace kp;
using cf = std::complex<float>;

static int g_failed = 0;
#define CHECK(c)                                                                                              \
  do {                                                                                                        \
    if (!(c)) g_failed++, std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c);          \
  } while (0)

constexpr double kFs = 20e6, kTone = 1000;

struct Signal {
  double sub_hz = 6.5e6;
  double noise = 0;
  double seconds = 0.6;
  double fs = kFs;
};

static std::vector<cf> make(const Signal &s) {
  const double fs = s.fs;
  std::vector<cf> x(static_cast<size_t>(s.seconds * fs));
  double ph = 0, sub = 0;
  uint64_t seed = 12345;
  const auto uniform = [&seed] {
    seed ^= seed << 13, seed ^= seed >> 7, seed ^= seed << 17;
    return static_cast<double>(seed >> 11) * (1.0 / 9007199254740992.0);
  };
  for (size_t i = 0; i < x.size(); i++) {
    const double t = i / fs;
    double mhz = 1.0 + 2 * std::sin(2 * M_PI * 15625 * t) + 0.8 * std::sin(2 * M_PI * 1.3e6 * t) +
                 0.3 * std::sin(2 * M_PI * 4.43e6 * t);
    if (s.sub_hz > 0) {
      sub = std::remainder(sub + 2 * M_PI * (s.sub_hz + 25e3 * std::sin(2 * M_PI * kTone * t)) / fs, 2 * M_PI);
      mhz += 0.4 * std::cos(sub);
    }
    ph = std::remainder(ph + 2 * M_PI * mhz * 1e6 / fs, 2 * M_PI);
    x[i] = cf(static_cast<float>(1000 * std::cos(ph)), static_cast<float>(1000 * std::sin(ph)));
    if (s.noise > 0) {
      const double r = 1000 * s.noise * std::sqrt(-2 * std::log(uniform() + 1e-12)), a = 2 * M_PI * uniform();
      x[i] += cf(static_cast<float>(r * std::cos(a)), static_cast<float>(r * std::sin(a)));
    }
  }
  return x;
}

static std::vector<float> hear(AudioDemod &d, const std::vector<cf> &x, size_t block = 65536) {
  std::vector<float> pcm;
  for (size_t at = 0; at < x.size(); at += block) d.feed(x.data() + at, std::min(block, x.size() - at), pcm);
  return pcm;
}

static void measure(const std::vector<float> &p, size_t n, double &tone, double &rest) {
  double s = 0, c = 0, all = 0;
  for (size_t i = p.size() - n; i < p.size(); i++) {
    const double a = 2 * M_PI * kTone * i / AudioDemod::kOutRate;
    s += p[i] * std::sin(a), c += p[i] * std::cos(a), all += p[i] * p[i];
  }
  tone = 2 * std::hypot(s, c) / n;
  rest = std::sqrt(std::max(0.0, all / n - tone * tone / 2));
}

static float loudest(const std::vector<float> &p, size_t from = 0) {
  float m = 0;
  for (size_t i = from; i < p.size(); i++) m = std::max(m, std::fabs(p[i]));
  return m;
}

static AudioOpts flat() {
  AudioOpts o;
  o.deemphasis_s = 0;
  return o;
}

static void tone_comes_back() {
  for (double sub : {6.0e6, 6.5e6}) {
    AudioOpts o = flat();
    o.subcarrier_hz = sub, o.scan = false;
    AudioDemod d(kFs, o);
    const auto p = hear(d, make({.sub_hz = sub}));
    double tone, rest;
    measure(p, 9600, tone, rest);
    CHECK(d.carrier());
    CHECK(std::fabs(tone - 0.5) < 0.02);
    CHECK(rest < 0.01);
  }
}

static void scan_finds_the_other() {
  AudioDemod d(kFs, flat());
  const auto p = hear(d, make({.sub_hz = 6.0e6, .seconds = 1.0}));
  double tone, rest;
  measure(p, 9600, tone, rest);
  CHECK(d.carrier());
  CHECK(d.subcarrier_hz() == 6.0e6);
  CHECK(std::fabs(tone - 0.5) < 0.02);
}

static void no_subcarrier_is_silence() {
  AudioDemod d(kFs);
  const auto p = hear(d, make({.sub_hz = 0, .seconds = 1.0}));
  CHECK(!d.carrier());
  CHECK(loudest(p) == 0);
}

static void noise_alone_is_silence() {
  AudioDemod d(kFs);
  const auto p = hear(d, make({.sub_hz = 0, .noise = 30, .seconds = 1.0}));
  CHECK(!d.carrier());
  CHECK(loudest(p) == 0);
}

static void rf_lost_is_muted_without_a_bang() {
  AudioDemod d(kFs, flat());
  auto x = make({});
  const auto gone = make({.sub_hz = 0, .noise = 30, .seconds = 0.2});
  x.insert(x.end(), gone.begin(), gone.end());
  const auto p = hear(d, x);
  CHECK(!d.carrier());
  CHECK(loudest(p, 9600) < 0.6f);
  CHECK(loudest(p, p.size() - 4800) == 0);
}

static void any_block_length() {
  const auto x = make({.seconds = 0.1});
  AudioDemod a(kFs), b(kFs);
  const auto p = hear(a, x), q = hear(b, x, 777);
  CHECK(p.size() == q.size());
  float apart = 0;
  for (size_t i = 0; i < std::min(p.size(), q.size()); i++) apart = std::max(apart, std::fabs(p[i] - q[i]));
  CHECK(apart < 1e-3f);
}

static void front_end_delivers_pcm_from_the_unfiltered_composite() {
  for (double fs : {20e6, 40e6}) {
    Signal signal;
    signal.seconds = 0.1;
    signal.fs = fs;
    const auto x = make(signal);
    FrontEnd fe(fs, 0, [](const Frame &) {});
    size_t samples = 0;
    double energy = 0;
    fe.set_audio_sink([&](const float *pcm, size_t n) {
      samples += n;
      for (size_t i = 0; i < n; i++) energy += static_cast<double>(pcm[i]) * pcm[i];
    });
    Demodulated block;
    fe.demod(x.data(), x.size(), block);
    CHECK(samples > 4500);
    CHECK(samples <= 4800);
    CHECK(energy > 0.01);
  }
}

static void disabled_audio_is_bypassed_and_can_be_enabled_live() {
  const auto x = make({.seconds = 0.12});
  FrontEnd fe(kFs, 0, [](const Frame &) {});
  std::atomic<bool> enabled{false};
  std::atomic<double> rate{0};
  size_t samples = 0;
  fe.set_audio_sink([&](const float *, size_t n) { samples += n; }, {}, &enabled, &rate);
  Demodulated block;
  fe.demod(x.data(), x.size(), block);
  CHECK(samples == 0);
  enabled.store(true, std::memory_order_relaxed);
  fe.demod(x.data(), x.size(), block);
  CHECK(samples > 5000);
  const size_t heard = samples;
  enabled.store(false, std::memory_order_relaxed);
  fe.demod(x.data(), x.size(), block);
  CHECK(samples == heard);
}

static void phase_impulse_is_rejected_without_carrier_chatter() {
  for (float amplitude : {1.f, 3.f, 10.f, 100.f}) {
    AudioDemod d(kFs, flat());
    auto x = make({.seconds = 0.35});
    std::vector<float> pcm;
    constexpr size_t block = 2048;
    const size_t at = x.size() / 2;
    size_t pos = 0;
    uint32_t rng = 0x1234567u;
    while (pos < at) {
      const size_t n = std::min(block, at - pos);
      d.feed(x.data() + pos, n, pcm);
      pos += n;
    }
    CHECK(d.carrier());
    // 600 IQ samples = 30 us at 20 MS/s. Replace phase, not merely amplitude.
    for (size_t i = 0; i < 600; ++i) {
      rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
      const float phase = static_cast<float>((rng / 4294967296.0) * 2.0 * M_PI);
      x[at + i] = cf(1000.f * amplitude * std::cos(phase), 1000.f * amplitude * std::sin(phase));
    }
    const size_t end = std::min(x.size(), at + static_cast<size_t>(0.06 * kFs));
    while (pos < end) {
      const size_t n = std::min(block, end - pos);
      d.feed(x.data() + pos, n, pcm);
      CHECK(d.carrier());
      pos += n;
    }
    d.feed(x.data() + pos, x.size() - pos, pcm);
    CHECK(d.carrier());
    const size_t first = static_cast<size_t>((at / kFs + 0.010) * AudioDemod::kOutRate);
    const size_t last = std::min(pcm.size(), static_cast<size_t>((at / kFs + 0.040) * AudioDemod::kOutRate));
    // Check every 5 ms window: a close/reopen cycle must not hide behind a later loud sample.
    constexpr size_t window = AudioDemod::kOutRate / 200;
    for (size_t begin = first; begin + window <= last; begin += window) {
      double energy = 0.0;
      for (size_t i = begin; i < begin + window; ++i) energy += pcm[i] * pcm[i];
      const float rms = static_cast<float>(std::sqrt(energy / window));
      CHECK(rms > 0.05f);
    }
  }
}

static void sustained_carrier_loss_closes_squelch() {
  AudioDemod d(kFs, flat());
  const auto good = make({.seconds = 0.15});
  std::vector<float> pcm;
  d.feed(good.data(), good.size(), pcm);
  CHECK(d.carrier());
  const auto gone = make({.sub_hz = 0, .noise = 30, .seconds = 0.12});
  d.feed(gone.data(), gone.size(), pcm);
  CHECK(!d.carrier());
}

static void short_gap_fades_without_losing_carrier_state() {
  AudioDemod d(kFs, flat());
  const auto before = hear(d, make({.seconds = 0.35}));
  CHECK(d.carrier());
  std::vector<float> fade;
  d.gap(fade, 200000);  // 10 ms missing at 20 MS/s, plus the 2 ms filter re-prime
  CHECK(d.carrier());
  CHECK(fade.size() == 576);
  CHECK(fade.back() == 0.f);
  CHECK(!before.empty());
}

static void rate_is_trimmed() {
  const auto x = make({});
  AudioDemod a(kFs), b(kFs);
  b.set_rate_ppm(500);
  const double na = static_cast<double>(hear(a, x).size()), nb = static_cast<double>(hear(b, x).size());
  CHECK(std::fabs(nb / na - 1.0005) < 0.0001);
}

int main(int argc, char **argv) {
  const TestCase cases[] = {KP_CASE(tone_comes_back), KP_CASE(scan_finds_the_other), KP_CASE(no_subcarrier_is_silence),
                            KP_CASE(noise_alone_is_silence), KP_CASE(rf_lost_is_muted_without_a_bang),
                            KP_CASE(any_block_length), KP_CASE(disabled_audio_is_bypassed_and_can_be_enabled_live),
                            KP_CASE(short_gap_fades_without_losing_carrier_state), KP_CASE(phase_impulse_is_rejected_without_carrier_chatter), KP_CASE(sustained_carrier_loss_closes_squelch), KP_CASE(rate_is_trimmed),
                            KP_CASE(front_end_delivers_pcm_from_the_unfiltered_composite)};
  run_cases(cases, argc, argv);
  return g_failed ? 1 : 0;
}
