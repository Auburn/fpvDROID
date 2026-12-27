// kp_elrs_tests: the ELRS finder (dsp/elrs.h) on streams made here as the adapter would see them at 2442 MHz, 40 MS/s:
// noise, ELRS links as LoRa packets that hop on the ELRS grid at several rates, and what must not be taken for one (a
// dongle that bursts on one frequency, Bluetooth, a link on Bluetooth's grid), handed on in 10 ms calls as the radio
// would (ctest: elrs.CASE).
//
//   kp_elrs_tests [CASE...]   every case, or those named; exits 1 if any fails
//   KP_ELRS_BURSTS=1          ... and every burst the finder kept, case by case
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <optional>
#include <random>
#include <vector>

#include "cases.h"
#include "elrs.h"

using namespace kp;

static int g_failed = 0;
#define CHECK(c)                                                                  \
  do {                                                                            \
    if (!(c)) {                                                                   \
      g_failed++;                                                                 \
      std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c);  \
    }                                                                             \
  } while (0)

// ---------------------------------------------------------------------------------------- the air
constexpr double kFs = 40e6, kCentre = 2442e6;
constexpr double kSpan = 16.5e6;    // radio.cpp's kEdge
constexpr double kNoiseSigma = 20;  // the chip's noise (12-bit counts), I and Q each
constexpr double kBw = 812.5e3;     // ELRS's LoRa bandwidth

// A stream of `seconds`, added to by each transmitter in turn.
struct Air {
  std::vector<cf> x;
  std::mt19937 rng{7};
  explicit Air(double seconds) : x(static_cast<size_t>(seconds * kFs)) {
    std::normal_distribution<float> n(0, kNoiseSigma);
    for (cf &v : x) v = cf(n(rng), n(rng));
  }
  // An amplitude that stands snr_db over the noise in a band bw_hz wide.
  static double amp(double snr_db, double bw_hz) {
    return std::sqrt(std::pow(10, snr_db / 10) * 2 * kNoiseSigma * kNoiseSigma * bw_hz / kFs);
  }
};

// One LoRa packet at mhz from t_s on, `symbols` chirps of spreading factor sf, the first 12 the preamble's (symbol 0).
static void lora(Air &air, double mhz, double t_s, int sf, int symbols, double a) {
  const double off = mhz * 1e6 - kCentre;
  if (std::fabs(off) > 19e6) return;  // outside what the chip passes
  const double n_chips = std::pow(2, sf), ts = n_chips / kBw;
  std::uniform_int_distribution<int> sym(0, static_cast<int>(n_chips) - 1);
  const size_t i0 = static_cast<size_t>(t_s * kFs), n = static_cast<size_t>(symbols * ts * kFs);
  double ph = 0;
  long k = -1;
  int value = 0;
  for (size_t i = 0; i < n && i0 + i < air.x.size(); i++) {
    const double t = i / kFs;
    if (const long now = static_cast<long>(t / ts); now != k) {
      k = now;
      value = k < 12 ? 0 : sym(air.rng);
    }
    const double u = std::fmod(t / ts - k + value / n_chips, 1.0);
    ph += 2 * M_PI * (off - kBw / 2 + kBw * u) / kFs;
    air.x[i0 + i] += cf(static_cast<float>(a * std::cos(ph)), static_cast<float>(a * std::sin(ph)));
  }
}

// An ELRS link: packets of `symbols` chirps every period_s, hop_every of them on one channel of grid_mhz + n (n in
// 0..79, a fixed pseudo-random order), snr_db over the noise in its 812.5 kHz.
struct Link {
  double period_s = 4e-3;
  int sf = 6, symbols = 43, hop_every = 4;
  double snr_db = 30, grid_mhz = kElrsGridMhz;
};
static void elrs(Air &air, const Link &l) {
  std::mt19937 order(11);
  std::uniform_int_distribution<int> ch(0, 79);
  int c = ch(order);
  const double a = Air::amp(l.snr_db, kBw);
  for (int k = 0; k * l.period_s < air.x.size() / kFs; k++) {
    if (k % l.hop_every == 0) c = ch(order);
    lora(air, l.grid_mhz + c, k * l.period_s, l.sf, l.symbols, a);
  }
}

// What the finder makes of the stream, handed on 10 ms at a time.
static std::optional<ElrsLink> watch(const Air &air) {
  ElrsWatch w;
  const size_t chunk = static_cast<size_t>(0.01 * kFs);
  for (size_t i = 0; i < air.x.size(); i += chunk) {
    const size_t n = std::min(chunk, air.x.size() - i);
    w.add(air.x.data() + i, n, kFs, kCentre, kSpan, i * 1e6 / kFs);
  }
  // past the stream's end, so that the last bursts are closed: a stretch of nothing but noise
  Air quiet(0.005);
  w.add(quiet.x.data(), quiet.x.size(), kFs, kCentre, kSpan, air.x.size() * 1e6 / kFs);
  if (std::getenv("KP_ELRS_BURSTS"))
    for (const ElrsBurst &b : w.bursts())
      std::fprintf(stderr, "    %.2f ms %.2f MHz %.0f us %.1f dB\n", b.t_us / 1e3, b.mhz, b.dur_us, b.peak_db);
  const auto l = w.link();
  if (l)
    std::fprintf(stderr, "  ELRS %.1f Hz, packets %.0f us, %d a hop, %d channels %.1f-%.1f MHz, %.0f dB\n", l->rate_hz,
                 l->packet_us, l->packets_per_hop, l->channels, l->lo_mhz, l->hi_mhz, l->peak_db);
  else
    std::fprintf(stderr, "  no ELRS (%zu bursts)\n", w.bursts().size());
  return l;
}

// ... handed on as a 2.4 GHz sweep would (radio.cpp, handle_sweep_elrs): 150 ms of the stream a step, the step's first
// 12 ms and the retune between steps (~40 ms, more on the first) not handed on.
static std::optional<ElrsLink> watch_steps(const Air &air) {
  ElrsWatch w;
  const size_t step = static_cast<size_t>(0.15 * kFs), skip = static_cast<size_t>(0.052 * kFs),
               bank = 8192;
  for (size_t at = skip; at + step <= air.x.size(); at += step + skip)
    for (size_t i = at; i < at + step; i += bank)
      w.add(air.x.data() + i, bank, kFs, kCentre, kSpan, i * 1e6 / kFs);
  if (std::getenv("KP_ELRS_BURSTS"))
    for (const ElrsBurst &b : w.bursts())
      std::fprintf(stderr, "    %.2f ms %.2f MHz %.0f us %.1f dB\n", b.t_us / 1e3, b.mhz, b.dur_us, b.peak_db);
  const auto l = w.link();
  if (l)
    std::fprintf(stderr, "  in steps: ELRS %.1f Hz, packets %.0f us, %d a hop, %d channels %.1f-%.1f MHz\n", l->rate_hz,
                 l->packet_us, l->packets_per_hop, l->channels, l->lo_mhz, l->hi_mhz);
  else
    std::fprintf(stderr, "  in steps: no ELRS (%zu bursts)\n", w.bursts().size());
  return l;
}

static void expect(const std::optional<ElrsLink> &l, double rate_hz, int per_hop) {
  CHECK(l.has_value());
  if (!l) return;
  CHECK(std::fabs(l->rate_hz - rate_hz) < 0.01 * rate_hz);
  CHECK(l->packets_per_hop == per_hop);
  CHECK(l->channels >= 5);
  CHECK(l->lo_mhz >= kElrsGridMhz && l->hi_mhz <= kElrsGridMhz + 79);
  // the channels it was seen on: grid channels, in order, within lo..hi, most of those counted
  CHECK(int(l->seen_mhz.size()) >= 3 && int(l->seen_mhz.size()) <= l->channels);
  for (size_t i = 0; i < l->seen_mhz.size(); i++) {
    const double m = l->seen_mhz[i];
    CHECK(std::fabs(m - kElrsGridMhz - std::round(m - kElrsGridMhz)) < 1e-6);
    CHECK(m >= l->lo_mhz && m <= l->hi_mhz);
    if (i) CHECK(m > l->seen_mhz[i - 1]);
  }
}

// ---------------------------------------------------------------------------------------- links
// 250 Hz as on the recording: SF6, ~3.4 ms packets every 4 ms, 4 a channel.
static void rate_250() {
  Air air(1.5);
  elrs(air, Link{});
  expect(watch(air), 250, 4);
}
// ... in a sweep's steps of 150 ms
static void rate_250_in_steps() {
  Air air(2);
  elrs(air, Link{});
  expect(watch_steps(air), 250, 4);
}
// The transmitter turned off: the bursts of the last 2 s still say there was a link, but it is not on the air now.
static void switched_off() {
  Air air(1.5), quiet(0.5);
  elrs(air, Link{});
  ElrsWatch w;
  const size_t chunk = static_cast<size_t>(0.01 * kFs);
  for (size_t i = 0; i < air.x.size(); i += chunk)
    w.add(air.x.data() + i, std::min(chunk, air.x.size() - i), kFs, kCentre, kSpan, i * 1e6 / kFs);
  CHECK(w.link().has_value());
  for (size_t i = 0; i < quiet.x.size(); i += chunk)
    w.add(quiet.x.data() + i, std::min(chunk, quiet.x.size() - i), kFs, kCentre, kSpan,
          (air.x.size() + i) * 1e6 / kFs);
  CHECK(!w.bursts().empty());  // its bursts are still kept ...
  CHECK(!w.link().has_value());  // ... but say nothing of now
}
// 500 Hz: SF5 (~39 us chirps), ~1.6 ms packets every 2 ms.
static void rate_500() {
  Air air(1.5);
  elrs(air, Link{.period_s = 2e-3, .sf = 5, .symbols = 41});
  expect(watch(air), 500, 4);
}
// 50 Hz: SF8 (~315 us chirps), ~12 ms packets every 20 ms, 2 a channel.
static void rate_50() {
  Air air(3);
  elrs(air, Link{.period_s = 20e-3, .sf = 8, .symbols = 38, .hop_every = 2});
  expect(watch(air), 50, 2);
}
// Far off: 12 dB over the noise in its channel.
static void weak() {
  Air air(1.5);
  elrs(air, Link{.snr_db = 12});
  expect(watch(air), 250, 4);
}
// The chip's gain stepping by up to 16 dB every 5 to 20 ms, the whole band with it, as on the recording.
static void gain_steps() {
  Air air(1.5);
  elrs(air, Link{});
  std::mt19937 r(3);
  std::uniform_real_distribution<double> len(5e-3, 20e-3), db(-16, 0);
  for (size_t i = 0; i < air.x.size();) {
    const size_t n = static_cast<size_t>(len(r) * kFs);
    const float g = static_cast<float>(std::pow(10, db(r) / 20));
    for (size_t k = i; k < std::min(i + n, air.x.size()); k++) air.x[k] *= g;
    i += n;
  }
  expect(watch(air), 250, 4);
}

// ---------------------------------------------------------------------------------------- what is not ELRS
static void noise_only() {
  Air air(1.5);
  CHECK(!watch(air));
}
// The dongle of the recording (300 us every 8 ms at 2448 MHz), and a LoRa link that never hops.
static void no_hops() {
  Air air(1.5);
  const double a = Air::amp(30, 1e6);
  for (double t = 0; t < 1.5; t += 8e-3) {
    double ph = 0;  // (from each burst's start: a phase counted from the stream's would lose its fractions in a float)
    for (size_t i = static_cast<size_t>(t * kFs), k = 0; k < static_cast<size_t>(300e-6 * kFs) && i < air.x.size();
         i++, k++) {
      ph += 2 * M_PI * (6e6 + 50e3 * std::sin(k * 0.01)) / kFs;  // at 2448 MHz, swinging 50 kHz
      air.x[i] += std::polar(static_cast<float>(a), static_cast<float>(ph));
    }
  }
  for (double t = 0; t < 1.5; t += 4e-3) lora(air, 2433.4, t, 6, 43, Air::amp(30, kBw));
  CHECK(!watch(air));
  CHECK(!watch_steps(air));
}
// Three dongles like the recording's, but on channels of the ELRS grid and every 4 ms, as a 250 Hz link sends: all
// that ELRS is but for the hops, seen in a sweep's steps.
static void dongles_in_steps() {
  Air air(2);
  const double a = Air::amp(30, 1e6);
  const struct {
    double mhz, phase_s;
  } d[] = {{2448.4, 0}, {2430.4, 1.3e-3}, {2455.4, 2.6e-3}};
  for (const auto &x : d)
    for (double t = x.phase_s; t < 2; t += 4e-3) lora(air, x.mhz, t, 6, 4, a);  // 315 us
  CHECK(!watch(air));
  CHECK(!watch_steps(air));
}
// Bluetooth: ~1 MHz of GFSK for 366 us of each 625 us slot, a new channel of 2402 + n MHz every slot.
static void bluetooth() {
  Air air(1.5);
  std::mt19937 r(5);
  std::uniform_int_distribution<int> ch(0, 78), bit(0, 1);
  const double a = Air::amp(30, 1e6);
  for (double t = 0; t < 1.5; t += 625e-6) {
    const double off = (2402 + ch(r)) * 1e6 - kCentre;
    if (std::fabs(off) > 19e6) continue;
    double ph = 0;
    int b = 0;
    for (size_t i = static_cast<size_t>(t * kFs), k = 0; k < static_cast<size_t>(366e-6 * kFs) && i < air.x.size();
         i++, k++) {
      if (k % 40 == 0) b = bit(r);  // 1 Mb/s
      ph += 2 * M_PI * (off + (b ? 160e3 : -160e3)) / kFs;
      air.x[i] += std::polar(static_cast<float>(a), static_cast<float>(ph));
    }
  }
  CHECK(!watch(air));
}
// An ELRS-like link on Bluetooth's grid (2402 + n MHz): 0.4 MHz off the ELRS grid on every channel.
static void off_grid() {
  Air air(1.5);
  elrs(air, Link{.grid_mhz = 2402});
  CHECK(!watch(air));
}

int main(int argc, char **argv) {
  static const TestCase cases[] = {KP_CASE(rate_250),  KP_CASE(rate_250_in_steps), KP_CASE(switched_off),
                                   KP_CASE(rate_500),  KP_CASE(rate_50),           KP_CASE(weak),
                                   KP_CASE(gain_steps), KP_CASE(noise_only),       KP_CASE(no_hops),
                                   KP_CASE(dongles_in_steps), KP_CASE(bluetooth),  KP_CASE(off_grid)};
  run_cases(cases, argc, argv);
  if (g_failed) std::fprintf(stderr, "%d checks failed\n", g_failed);
  return g_failed ? 1 : 0;
}
