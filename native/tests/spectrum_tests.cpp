// kp_spectrum_tests: the Spectrum tab's sweep plan (Sweep) and band picture (BandMap, find_carriers) from sweep steps
// made here, the FFT under every spectrum, what a scan step finds whole or cut (find_step_signals), and a watch's live
// SNR (LiveSnr) (ctest: "spectrum"). Plain checks, as in radio_tests.cpp.
//
//   kp_spectrum_tests          every check; exits 1 if any fails
//   kp_spectrum_tests --time   what an FFT and a sweep step's spectrum cost, planned (Fft) and as fft_inplace was
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>
#include <random>
#include <vector>

#include "live_snr.h"
#include "scan.h"
#include "spectrum.h"
#include "sweep.h"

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

// ---------------------------------------------------------------------------------------- the air
struct Tx {
  double mhz, width_mhz;
  float db;   // over the noise
  bool flat;  // digital (a flat top, steep sides); else an FM video hump
};

static constexpr double kFs = 40e6, kUse = ScanPlan::kEdge;  // a step's sample rate and the span of it used

// One retune's spectrum as the radio takes it: 40 MS/s, 1024 bins (fftshifted, dB), centred on the hardware centre
// centre_hz, with a gain of its own (the chip's AGC), the chip's passband (its floor 3.5 dB down at +-16.5 MHz) and
// noise.
static std::vector<float> step_db(const std::vector<Tx> &air, double centre_hz, float gain, std::mt19937 &rng) {
  constexpr int kN = 1024;
  std::normal_distribution<float> noise(0, 1);
  std::vector<float> db(kN);
  for (int i = 0; i < kN; i++) {
    const double off = (i - kN / 2) * kFs / kN, f = (centre_hz + off) / 1e6;
    double p = 1.0;  // the noise, linear
    for (const auto &s : air) {
      const double x = (f - s.mhz) / (s.width_mhz / 2), lvl = std::pow(10.0, s.db / 10);
      p += s.flat ? (std::fabs(x) < 1 ? lvl : 0) : lvl * std::exp(-x * x * 1.6);
    }
    db[i] = static_cast<float>(10 * std::log10(p) + gain + bw40_passband_db(off) + 0.3 * noise(rng));
  }
  return db;
}

// What the radio's sweep does (radio.cpp: handle_sweep), pass after pass of the radio's own plan (Sweep), each step's
// +-16.5 MHz into the map.
static BandMap swept(const std::vector<Tx> &air, int passes, unsigned seed = 3) {
  std::mt19937 rng(seed);
  std::uniform_real_distribution<float> gain(-6, 6);
  BandMap map(Sweep::kBandLo, Sweep::kBandHi, Sweep::kBandBin);
  Sweep sweep;
  sweep.start(5635e6, 5955e6);
  int64_t t = 1000;
  for (int pass = 0; pass < passes; pass++, sweep.pass_done()) {
    for (double c : sweep.pass()) {
      const float g = gain(rng);
      const std::vector<float> db = step_db(air, c, g, rng);
      map.add(smooth_db(db, kFs / db.size()), kFs, c, kUse, t);
      t += 180;  // ~2 s a pass
    }
  }
  return map;
}

static std::vector<Carrier> carriers_of(const BandMap &map) {
  double first = 0;
  const auto db = map.get(5635e6, 5955e6, &first);
  return find_carriers(db, first, map.bin_hz());
}

// the carrier nearest mhz, or nullptr
static const Carrier *at(const std::vector<Carrier> &cs, double mhz) {
  const Carrier *best = nullptr;
  for (const auto &c : cs)
    if (std::fabs(c.mhz - mhz) < 3 && (!best || std::fabs(c.mhz - mhz) < std::fabs(best->mhz - mhz))) best = &c;
  return best;
}

// ---------------------------------------------------------------------------------------- the tests
// Nothing on the air: the picture is the floor, everywhere (every step's gain and the chip's passband taken out), and
// nothing is found. No dips at the steps' DC points, which the other grid's steps see 15 MHz off their centres, where
// the passband is 2.8 dB down: left in, they read 2-2.5 dB under the bins around them.
static void the_floor_is_flat_and_empty() {
  const BandMap map = swept({}, 4);
  double first = 0;
  const auto db = map.get(5635e6, 5955e6, &first);
  int unseen = 0;
  float lo = 1e9f, hi = -1e9f;
  for (float v : db) {
    if (v == BandMap::kNone) { unseen++; continue; }
    lo = std::min(lo, v);
    hi = std::max(hi, v);
  }
  CHECK(unseen == 0);   // the DC points of one pass are seen by the next
  CHECK(lo > -1 && hi < 1.5f);
  float dip = 0;  // the deepest 1.5 MHz (3 bins) under the median of the 13.5 MHz (27 bins) around it
  for (size_t i = 12; unseen == 0 && i + 15 <= db.size(); i++) {
    std::vector<float> around(db.begin() + static_cast<long>(i) - 12, db.begin() + static_cast<long>(i) + 15);
    dip = std::min(dip, (db[i] + db[i + 1] + db[i + 2]) / 3 - median_of(around));
  }
  CHECK(dip > -0.6f);
  CHECK(carriers_of(map).empty());
}

// An analog transmitter and DJI's 20 MHz and 40 MHz channels: found where they are, as wide as they are.
static void signals_are_found_where_and_as_wide_as_they_are() {
  const auto cs = carriers_of(swept({{5658.4, 12, 22, false}, {5735, 20, 25, true}, {5770, 40, 20, true}}, 4));
  CHECK(cs.size() == 3);
  const Carrier *analog = at(cs, 5658.4), *narrow = at(cs, 5735), *wide = at(cs, 5770);
  CHECK(analog && narrow && wide);
  if (narrow) CHECK(std::fabs(narrow->width_mhz - 20) < 2 && std::fabs(narrow->snr_db - 25) < 2);
  if (wide) CHECK(std::fabs(wide->width_mhz - 40) < 2 && std::fabs(wide->snr_db - 20) < 2);
  if (analog) CHECK(analog->width_mhz < 25);   // under the width that reads as one of DJI's wide modes
}

// A signal wider than a step's span (DJI O4 at 60 MHz, a weak 40 MHz one) leaves no noise in the steps inside it:
// their floor comes from the steps around them, and it is found whole, not as two edges.
static void a_signal_wider_than_a_step_is_found_whole() {
  auto cs = carriers_of(swept({{5794.5, 60, 18, true}}, 4));
  CHECK(cs.size() == 1);
  if (!cs.empty()) CHECK(std::fabs(cs[0].mhz - 5794.5) < 1.5 && std::fabs(cs[0].width_mhz - 60) < 2);
  cs = carriers_of(swept({{5878, 40, 12, true}}, 4));
  CHECK(cs.size() == 1);
  if (!cs.empty()) CHECK(std::fabs(cs[0].mhz - 5878) < 1.5 && std::fabs(cs[0].width_mhz - 40) < 2);
}

// Bins not seen again within the time asked are forgotten; a gap of up to 3 MHz between seen bins is bridged.
static void forget_and_bridge() {
  BandMap map(5600e6, 5700e6, 0.5e6);
  std::vector<float> db(1024, 0.f);  // flat: its own smoothing
  map.add(db, 40e6, 5650e6, 16.5e6, 1000);
  double first = 0;
  auto out = map.get(5640e6, 5660e6, &first);
  bool all = true;
  for (float v : out) all = all && v != BandMap::kNone;
  CHECK(all);  // the DC point (+-0.75 MHz) is left out of the step, and bridged
  map.forget(5600e6, 5700e6, 2000);
  out = map.get(5640e6, 5660e6, &first);
  bool none = true;
  for (float v : out) none = none && v == BandMap::kNone;
  CHECK(none);
}

// What a scan step sees cut by an edge.
static std::vector<CutSignal> cut_in(const std::vector<float> &db) { return find_step_signals(db, kFs, kUse).cut; }

// A scan step's signals (radio.cpp: handle_scan): find_step_signals finds the ones it sees whole, and those an edge
// of its +-kEdge cuts. F2 (5760 MHz, 18 MHz wide) halfway between the 5750 and 5770 steps is cut in both: by
// the 5750 one's top edge, then by the 5770 one's bottom edge, and neither sees it whole.
static void a_signal_between_two_steps_is_cut_in_both() {
  std::mt19937 rng(5);
  const std::vector<Tx> f2 = {{5760, 18, 30, true}};
  StepSignals s = find_step_signals(step_db(f2, 5750e6, 4, rng), kFs, kUse);
  CHECK(s.whole.empty() && s.cut.size() == 1);
  auto cut = s.cut;
  if (cut.size() == 1) {
    CHECK(cut[0].cut_hi);
    CHECK(std::fabs(cut[0].f0_hz - 1e6) < 0.3e6 && cut[0].f1_hz == kUse);  // its bottom end, 5751 MHz, is seen
    CHECK(std::fabs(cut[0].snr_db - 30) < 1.5);
  }
  s = find_step_signals(step_db(f2, 5770e6, -5, rng), kFs, kUse);
  CHECK(s.whole.empty() && s.cut.size() == 1);
  cut = s.cut;
  if (cut.size() == 1) {
    CHECK(!cut[0].cut_hi);
    CHECK(cut[0].f0_hz == -kUse && std::fabs(cut[0].f1_hz + 1e6) < 0.3e6);  // its top end, 5769 MHz
    CHECK(std::fabs(cut[0].snr_db - 30) < 1.5);
  }
  // an FM video hump (soft sides: 6 dB over the floor from about 5752 to 5776 MHz) is cut the same way
  cut = cut_in(step_db({{5764, 16, 20, false}}, 5750e6, 0, rng));
  CHECK(cut.size() == 1);
  if (cut.size() == 1) CHECK(cut[0].cut_hi && cut[0].f0_hz > 1e6 && cut[0].f0_hz < 3.5e6);
}

// Whole inside a step is only a hump. A signal wider than the step (an 80 MHz Wi-Fi channel) leaves nothing over
// the floor, and a sliver of one inside an edge (under kHumpMinHz) is not listed, nor is the noise; one cut at each
// edge of a step, both.
static void cut_signals_whole_wide_and_slivers() {
  std::mt19937 rng(6);
  StepSignals s = find_step_signals(step_db({{5769, 18, 35, true}}, 5770e6, 0, rng), kFs, kUse);  // R4
  CHECK(s.whole.size() == 1 && s.cut.empty());
  s = find_step_signals(step_db({{5775, 80, 15, true}}, 5770e6, 0, rng), kFs, kUse);
  CHECK(s.whole.empty() && s.cut.empty());
  CHECK(cut_in(step_db({{5785, 18, 30, true}}, 5760e6, 0, rng)).empty());  // 5776..: 0.5 MHz in
  CHECK(cut_in(step_db({{5783, 18, 30, true}}, 5760e6, 0, rng)).empty());  // 5774..: 2.5 MHz in
  CHECK(cut_in(step_db({}, 5760e6, 3, rng)).empty());
  const auto cut = cut_in(step_db({{5750, 18, 25, true}, {5790, 18, 12, true}}, 5770e6, 0, rng));
  CHECK(cut.size() == 2);
  if (cut.size() == 2) {
    CHECK(!cut[0].cut_hi && std::fabs(cut[0].f1_hz + 11e6) < 0.3e6);  // 5741..5759: its top end
    CHECK(cut[1].cut_hi && std::fabs(cut[1].f0_hz - 11e6) < 0.3e6);   // 5781..5799: its bottom end
    // their levels, the chip's passband (1.1 to 3.5 dB down over the parts inside) taken out
    for (int k = 0; k < 2; k++) CHECK(std::fabs(cut[k].snr_db - (k ? 12 : 25)) < 0.7f);
  }
}

// A weak analog VTX: only its peaks stand over the noise (the sync tips, blanking, a bright sky), none of them as wide
// as a hump has to be. It is found where it is all the same, once, wherever in the step it lies, and cut where an edge
// cuts it. Noise alone is nothing, two signals further apart than its peaks are two, and beside a strong signal, whole
// or cut, nothing is found in its skirts.
static void a_weak_vtx_is_found_by_its_peaks() {
  std::mt19937 rng(9);
  const auto vtx = [](double mhz, float db) {
    return std::vector<Tx>{{mhz - 2.6, 1.6, db, false}, {mhz + 0.2, 1.6, db, false}, {mhz + 2.8, 1.6, db, false}};
  };
  for (double off : {-11.0, -7.0, 0.0, 3.0, 9.0, 11.0}) {
    const StepSignals s = find_step_signals(step_db(vtx(5770 + off, 9), 5770e6, 5, rng), kFs, kUse);
    CHECK(s.whole.size() == 1 && s.cut.empty());
    if (s.whole.size() != 1) continue;
    CHECK(std::fabs(s.whole[0].offset_hz / 1e6 - off) < 0.7 && std::fabs(s.whole[0].snr_db - 9) < 1.5f);
  }
  const StepSignals at_the_edge = find_step_signals(step_db(vtx(5785, 12), 5770e6, 5, rng), kFs, kUse);
  CHECK(at_the_edge.whole.empty() && at_the_edge.cut.size() == 1 && at_the_edge.cut[0].cut_hi);
  for (int k = 0; k < 200; k++) {
    const StepSignals s = find_step_signals(step_db({}, 5770e6, 0, rng), kFs, kUse);
    CHECK(s.whole.empty() && s.cut.empty());
  }
  auto two = vtx(5762, 9);
  for (const Tx &t : vtx(5777, 9)) two.push_back(t);
  CHECK(find_step_signals(step_db(two, 5770e6, 0, rng), kFs, kUse).whole.size() == 2);
  for (float db : {12.f, 25.f, 45.f}) {
    const StepSignals s = find_step_signals(step_db({{5769, 9, db, false}}, 5770e6, 0, rng), kFs, kUse);
    CHECK(s.whole.size() == 1 && s.cut.empty());
    const StepSignals c = find_step_signals(step_db({{5784, 9, db, false}}, 5770e6, 0, rng), kFs, kUse);
    CHECK(c.whole.empty() && c.cut.size() == 1);
  }
}

// A VTX next to the phone, and weak humps less than 2 MHz apart from its foot to the step's other edge (its skirts,
// spurs and mirror image). It is found by itself, 6 dB over the floor: 4 dB over it, with dips passed over, all of them
// are one signal that the edge cuts.
static void a_vtx_close_by_is_found_beside_its_spurs() {
  std::mt19937 rng(10);
  std::vector<Tx> air = {{5777, 5, 38, false}};
  for (double mhz = 5751.2; mhz < 5770; mhz += 3) air.push_back({mhz, 1.6, 9, false});
  const StepSignals s = find_step_signals(step_db(air, 5770e6, 0, rng), kFs, kUse);
  CHECK(s.whole.size() == 1 && s.cut.empty());
  if (s.whole.size() != 1) return;
  CHECK(std::fabs(s.whole[0].offset_hz / 1e6 - 7) < 0.3 && std::fabs(s.whole[0].snr_db - 38) < 1);
}

// The sweep's plan: steps 30 MHz apart on the 5 MHz grid across the whole span, every other pass on a grid half a
// step over, a new sweep from the first grid; the span kept inside the band picture, and a span of nothing still a
// step (the DSP thread retunes to the first at once).
static void the_sweep_covers_its_span_on_two_grids() {
  Sweep s;
  s.start(5955e6, 5635e6);  // either order
  CHECK(s.lo() == 5635e6 && s.hi() == 5955e6);
  const auto a = s.pass();
  s.pass_done();
  const auto b = s.pass();
  CHECK(s.passes() == 1);
  for (const auto *p : {&a, &b}) {
    CHECK(!p->empty());
    // each end within a half step of a centre (the 5 MHz grid may move a centre 2.5 MHz)
    CHECK(p->front() - Sweep::kStep / 2 <= s.lo() + 2.5e6 && p->back() + Sweep::kStep / 2 >= s.hi());
    for (size_t i = 0; i < p->size(); i++) {
      CHECK(std::fmod((*p)[i], 5e6) == 0);
      if (i) CHECK((*p)[i] - (*p)[i - 1] == Sweep::kStep);
    }
  }
  CHECK(std::fabs(std::fabs(a.front() - b.front()) - Sweep::kStep / 2) <= 2.5e6);
  s.pass_done();
  CHECK(s.pass() == a);
  s.start(5800e6, 5800e6);
  CHECK(s.passes() == 0 && s.pass().size() == 1);
  s.start(5000e6, 7000e6);
  CHECK(s.lo() == Sweep::kBandLo && s.hi() == Sweep::kBandHi);
}

// ---------------------------------------------------------------------------------------- the FFT
// fft_inplace as it was before Fft: its twiddles by recurrence, as it went (Psd ran on it, and the digital timing on a
// planned copy of its own). Kept here to show that Fft changes nothing but the rounding.
static void fft_before(cf *x, int n) {
  for (int i = 1, j = 0; i < n; i++) {
    int bit = n >> 1;
    for (; j & bit; bit >>= 1) j ^= bit;
    j ^= bit;
    if (i < j) std::swap(x[i], x[j]);
  }
  for (int len = 2; len <= n; len <<= 1) {
    const double a = -2 * M_PI / len;
    const cf wl(static_cast<float>(std::cos(a)), static_cast<float>(std::sin(a)));
    for (int i = 0; i < n; i += len) {
      cf w(1, 0);
      for (int k = 0; k < len / 2; k++) {
        const cf u = x[i + k], v = x[i + k + len / 2] * w;
        x[i + k] = u + v;
        x[i + k + len / 2] = u - v;
        w *= wl;
      }
    }
  }
}

// The largest difference between a and b, over the largest |b|.
template <class A, class B>
static double rel_err(const A &a, const B &b) {
  double e = 0, top = 0;
  for (size_t i = 0; i < b.size(); i++) {
    e = std::max(e, std::abs(std::complex<double>(a[i]) - std::complex<double>(b[i])));
    top = std::max(top, std::abs(std::complex<double>(b[i])));
  }
  return e / top;
}

// The planned FFT gives what a DFT worked out in double gives, to within float rounding, windowed or not, and so what
// fft_inplace gave before (and gives now: it runs a plan of its own).
static void the_fft_is_the_dft() {
  std::mt19937 rng(5);
  std::normal_distribution<float> nd(0, 300);
  for (int n : {2, 8, 256, 1024}) {
    std::vector<cf> x(n);
    for (auto &v : x) v = cf(nd(rng), nd(rng));
    const std::vector<float> w = hann(n);
    std::vector<std::complex<double>> dft(n), dft_w(n);
    for (int k = 0; k < n; k++)
      for (int i = 0; i < n; i++) {
        const std::complex<double> e = std::polar(1.0, -2 * M_PI * static_cast<double>(k) * i / n);
        dft[k] += std::complex<double>(x[i]) * e;
        dft_w[k] += std::complex<double>(x[i]) * static_cast<double>(w[i]) * e;
      }
    const Fft fft(n);
    std::vector<cf> planned = x, before = x, windowed(n), inplace = x;
    fft.run(planned.data());
    fft.run(x.data(), w.data(), windowed.data());
    fft_before(before.data(), n);
    fft_inplace(inplace.data(), n);
    std::printf("FFT %4d: planned %.1e, windowed %.1e, before %.1e off the DFT; planned %.1e off before\n", n,
                rel_err(planned, dft), rel_err(windowed, dft_w), rel_err(before, dft), rel_err(planned, before));
    CHECK(rel_err(planned, dft) < 1e-6);
    CHECK(rel_err(windowed, dft_w) < 1e-6);
    CHECK(rel_err(planned, before) < 1e-5);
    CHECK(rel_err(inplace, planned) == 0);
  }
}

template <class F>
static double us_per(int runs, F f) {
  const auto t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < runs; i++) f();
  return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count() / runs;
}

// What one FFT costs, planned and as before, and a sweep step's spectrum (Psd: 12 ms at 40 MS/s, 1024 points, half
// overlapping) with the planned one.
static void time_it() {
  std::mt19937 rng(5);
  std::normal_distribution<float> nd(0, 300);
  for (int n : {64, 256, 1024}) {
    const int runs = 4000000 / n;
    std::vector<cf> x(n), y(n);
    for (auto &v : x) v = cf(nd(rng), nd(rng));
    const Fft fft(n);
    const std::vector<float> w = hann(n);
    const double planned = us_per(runs, [&] { fft.run(x.data(), w.data(), y.data()); });
    const double before = us_per(runs, [&] {
      for (int i = 0; i < n; i++) y[i] = x[i] * w[i];
      fft_before(y.data(), n);
    });
    std::printf("FFT of %4d points, windowed: planned %.2f us, before %.2f us (%.2fx)\n", n, planned, before,
                before / planned);
  }
  std::vector<cf> step(480000);
  for (auto &v : step) v = cf(nd(rng), nd(rng));
  Psd psd(1024);
  const double ms = us_per(50, [&] {
    psd.reset();
    psd.add(step.data(), step.size());
  }) / 1000;
  std::printf("a sweep step's spectrum (%d FFTs of 1024): %.2f ms\n", psd.frames(), ms);
}

// A watch's live spectrum as the radio takes it (LiveSnr): fs wide, 1024 bins (fftshifted, dB)
// centred on the hardware centre, an FM video hump width_mhz wide db over the noise vtx_hz from the centre (none with
// db 0), the adapter's DC at 0 Hz (a spike 25 dB up), noise, and at 40 MS/s the chip's passband.
static std::vector<float> watch_db(double fs, double vtx_hz, double width_mhz, float db, std::mt19937 &rng) {
  constexpr int kN = 1024;
  std::normal_distribution<float> noise(0, 1);
  std::vector<float> out(kN);
  for (int i = 0; i < kN; i++) {
    const double off = (i - kN / 2) * fs / kN, x = (off - vtx_hz) / (width_mhz * 1e6 / 2);
    double p = 1.0 + (db > 0 ? std::pow(10.0, db / 10) * std::exp(-x * x * 1.6) : 0);
    if (std::abs(i - kN / 2) <= 1) p += std::pow(10.0, 2.5);
    out[i] = static_cast<float>(10 * std::log10(p) + (fs == 40e6 ? bw40_passband_db(off) : 0) + 0.3 * noise(rng));
  }
  return out;
}

// A watch places its VTX (read_carrier: centre_hz), on its channel or a few MHz off it: at 40 MS/s with the
// carrier expected 7 MHz over the stream's centre (off-centre tuning: the adapter's DC inside the span), and at 20
// MS/s on the centre. Nothing on the air, or a carrier too weak to place, is not placed.
static void a_watch_places_its_carrier() {
  std::mt19937 rng(9);
  const auto placed = [](std::optional<double> at, double vtx_hz, double within_hz, const char *what) {
    const bool ok = at && std::fabs(*at - vtx_hz) < within_hz;
    CHECK(ok);
    if (!ok) std::fprintf(stderr, "  %s: the VTX at %+.2f MHz placed at %s%+.2f MHz\n", what, vtx_hz / 1e6,
                          at ? "" : "(none) ", at ? *at / 1e6 : 0.0);
  };
  constexpr double kShift = 7e6, kSpan = 8e6;
  for (double off : {0.0, 1.5e6, -2.5e6, 4e6})
    placed(read_carrier(watch_db(40e6, kShift + off, 16, 20, rng), 40e6, kShift, kSpan, kUse).centre_hz, kShift + off, 0.25e6,
           "40 MS/s");
  for (double off : {0.0, 1e6, -2e6})
    placed(read_carrier(watch_db(20e6, off, 10, 15, rng), 20e6, 0, kSpan, kSpan).centre_hz, off, 0.3e6, "20 MS/s");
  CHECK(!read_carrier(watch_db(40e6, kShift, 16, 0, rng), 40e6, kShift, kSpan, kUse).centre_hz);
  CHECK(!read_carrier(watch_db(40e6, kShift, 16, 3, rng), 40e6, kShift, kSpan, kUse).centre_hz);
  CHECK(!read_carrier(watch_db(20e6, 0, 10, 0, rng), 20e6, 0, kSpan, kSpan).centre_hz);
}

// The live SNR (LiveSnr), from a bank's words, two FFTs a bank: what it says of an FM carrier in noise is what a
// spectrum of every sample of the same 12 ms says (Psd), at both rates, on the stream's centre and beside it; a reading
// comes with the last bank of those 12 ms, then half a second passes; and told of another stream, it begins again on
// that one at once.
static void the_live_snr_is_the_whole_spectrums() {
  constexpr size_t kBank = 8192;
  std::mt19937 rng(11);
  std::normal_distribution<float> noise(0, 1);
  for (const double fs : {40e6, 20e6})
    for (const double shift : {0.0, 6e6})
      for (const float amp : {60.f, 25.f}) {
        if (fs == 20e6 && shift != 0) continue;
        const size_t banks = static_cast<size_t>(std::ceil(0.012 * fs / kBank));
        LiveSnr live;
        Psd psd(1024);
        std::vector<uint8_t> words(8 * kBank);
        std::vector<cf> iq(kBank);
        double phase = 0, video = 0;
        std::optional<CarrierReading> got;
        int64_t t = 1000;
        for (size_t b = 0; b < banks; b++) {
          CHECK(!got);
          for (size_t i = 0; i < kBank; i++) {
            video += 0.02 * noise(rng) - 0.004 * video;  // brightness that wanders, +-2 MHz or so of the carrier
            phase += 2 * M_PI * (shift + 4e6 * video) / fs;
            uint64_t w = 0;
            const float part[2] = {static_cast<float>(amp * std::cos(phase)) + 12 * noise(rng),
                                   static_cast<float>(amp * std::sin(phase)) + 12 * noise(rng)};
            for (int k = 0; k < 2; k++) w |= (static_cast<uint64_t>(std::lround(part[k])) & 0xFFF) << (12 * k);
            w |= (rng() & 0xFFFFFFull) << 24;  // antenna B: anything
            std::memcpy(&words[8 * i], &w, 8);
            iq[i] = {std::round(part[0]), std::round(part[1])};
          }
          psd.add(iq.data(), iq.size());
          got = live.bank(words.data(), kBank, fs, shift, t);
        }
        CHECK(got.has_value());
        if (!got) continue;
        const double span = 8e6, pass = fs == 40e6 ? kUse : span;
        const CarrierReading all = read_carrier(psd.db(), fs, shift, span, pass);
        CHECK(std::fabs(got->snr_db - all.snr_db) < 0.7);
        CHECK(got->centre_hz && all.centre_hz && std::fabs(*got->centre_hz - *all.centre_hz) < 150e3);
        // the next stretch begins half a second on, and ends 12 ms later
        CHECK(!live.bank(words.data(), kBank, fs, shift, t + 499));
        size_t n = 1;
        for (t += 500; n < 200 && !live.bank(words.data(), kBank, fs, shift, t); n++) t++;
        CHECK(n == banks);
        // ... and one begun is given up for another stream's
        t += 500;
        for (size_t b = 0; b + 1 < banks; b++) CHECK(!live.bank(words.data(), kBank, fs, shift, t));
        live.restart();
        for (n = 1; n < 200 && !live.bank(words.data(), kBank, 60e6 - fs, shift, t); n++) {}
        CHECK(n == static_cast<size_t>(std::ceil(0.012 * (60e6 - fs) / kBank)));
      }
}

int main(int argc, char **argv) {
  if (argc > 1 && std::strcmp(argv[1], "--time") == 0) {
    time_it();
    return 0;
  }
  the_fft_is_the_dft();
  the_sweep_covers_its_span_on_two_grids();
  the_floor_is_flat_and_empty();
  signals_are_found_where_and_as_wide_as_they_are();
  a_signal_wider_than_a_step_is_found_whole();
  forget_and_bridge();
  a_signal_between_two_steps_is_cut_in_both();
  cut_signals_whole_wide_and_slivers();
  a_weak_vtx_is_found_by_its_peaks();
  a_vtx_close_by_is_found_beside_its_spurs();
  a_watch_places_its_carrier();
  the_live_snr_is_the_whole_spectrums();
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
