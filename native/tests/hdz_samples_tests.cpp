// kp_hdz_samples_tests: what HDZero's front end does to the samples themselves, each part against its definition (ctest:
// "hdz_samples.*"): the resampler (dsp/hdz/resample.h), with the adapter's DC filter undone and lost samples told by
// their place, and the FFT (dsp/hdz/fft.h), in 32-bit floats and in 16-bit ones as a phone runs them
// (dsp/hdz/arithmetic.h). The decoder as a whole is kp_hdz_tests'.
//
//   kp_hdz_samples_tests          every case; exits 1 if any fails
//   kp_hdz_samples_tests -v       ... with each run's numbers
//   kp_hdz_samples_tests NAME...  those cases alone (--list: their names), as ctest runs them: an entry a case
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "band.h"
#include "cases.h"
#include "eight.h"
#include "fft.h"
#include "hdz_tests.h"
#include "hdz_tx.h"
#include "resample.h"
#include "tables.h"

// A 16-bit float's range and rounding (eight.h Eight16), the same in a phone's own arithmetic and in what stands in for it
// elsewhere: over 65504 there is no number, only infinity, whatever comes of it after. So a sum that does not fit on a
// phone is caught on any machine.
static void a_half_floats_range() {
  if (no_half()) return;
  using E = hdz::Eight16;
  const auto kept = [](double v) { return hdz::half_value(E::from(v)); };
  CHECK(kept(65504) == 65504 && kept(-65504) == -65504 && kept(65519) == 65504);
  CHECK(std::isinf(kept(65520)) && std::isinf(kept(140000)) && std::isinf(kept(1e9)) && kept(-70000) < -1e30f);
  CHECK(kept(2049) == 2048 && kept(2051) == 2052);              // (11 bits: a tie to the even one)
  CHECK(kept(0x1p-24) == 0x1p-24f && kept(0x1p-26) == 0);       // (the least there is)
  // a's and b's sum, difference and product
  const auto worked_out = [](float a, float b) {
    uint16_t x[8], y[8], out[3][8];
    std::fill(x, x + 8, E::from(a)), std::fill(y, y + 8, E::from(b));
    const uint16_t *const px = x, *const py = y;
    uint16_t *const sum = out[0], *const less = out[1], *const times = out[2];
    E::run([=]() KP_LANE_FN {
      const auto p = E::load(px), q = E::load(py);
      E::store(sum, p + q), E::store(less, p - q), E::store(times, p * q);
    });
    return std::array{hdz::half_value(out[0][5]), hdz::half_value(out[1][5]), hdz::half_value(out[2][5])};
  };
  const auto fits = worked_out(200, 300), over = worked_out(35000, 35000), under = worked_out(-300, 300);
  CHECK(fits[0] == 500 && fits[1] == -100 && fits[2] == 60000);  // (60000: a 16-bit float has it)
  CHECK(std::isinf(over[0]) && over[1] == 0 && std::isinf(over[2]));
  CHECK(under[0] == 0 && std::isinf(under[2]) && under[2] < 0);
  const auto after = worked_out(INFINITY, 1);
  CHECK(std::isinf(after[0]) && std::isinf(after[1]) && std::isinf(after[2]));
}

// The resampler (resample.h), eight groups of inputs side by side, in its two arithmetics: Float, and Half, which the
// phones run.
using Complexes = std::vector<std::complex<float>>;
static Complexes resampled(hdz::Resampler &&rs, const std::vector<int16_t> &iq, size_t chunk, int up) {
  Complexes y;
  hdz::Samples some;
  for (size_t at = 0; at < iq.size() / 2; at += chunk) {
    rs.process(&iq[2 * at], std::min(chunk, iq.size() / 2 - at), some);
    for (size_t i = 0; i < some.size(); i++) y.emplace_back(hdz::half_value(some.re[i]), hdz::half_value(some.im[i]));
  }
  CHECK(y.size() == iq.size() / 2 / hdz::Resampler::BLOCK * hdz::Resampler::BLOCK * size_t(up) / 40);  // (whole blocks')
  return y;
}
static double db_apart(const Complexes &y, const Complexes &from) {
  double err = 0, sig = 0;
  for (size_t i = 0; i < from.size(); i++) err += std::norm(y[i] - from[i]), sig += std::norm(from[i]);
  return 10 * std::log10(err / sig);
}
static bool same_bits(const Complexes &a, const Complexes &b) {
  return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof a[0]) == 0;
}

// What the resampler is, straight from its definition: input n turned by the offset, and output t the sum of the 24
// inputs up to the 40 t / UP-th, each times the Kaiser-windowed sinc's tap at its distance; worked out in doubles.
static Complexes as_defined(const std::vector<int16_t> &iq, double offset_hz, hdz::Band band) {
  const int up = hdz::msps(band), taps = 24 * up;
  const double fc = (band == hdz::Band::Narrow ? 8.12 : 12.9) / (40.0 * up), mid = (taps - 1) / 2.0;
  const auto bessel_i0 = [](double x) {
    double sum = 1, term = 1;
    for (int k = 1; k < 40; k++) sum += term *= (x / (2 * k)) * (x / (2 * k));
    return sum;
  };
  std::vector<double> h(taps);
  double sum = 0;
  for (int j = 0; j < taps; j++) {
    const double t = j - mid, r = t / mid;  // (never 0: an even number of taps)
    h[j] = std::sin(2 * M_PI * fc * t) / t * bessel_i0(4.0 * std::sqrt(std::max(0.0, 1 - r * r)));
    sum += h[j];
  }
  std::vector<std::complex<double>> x(iq.size() / 2);
  for (size_t n = 0; n < x.size(); n++)
    x[n] = std::complex<double>(iq[2 * n], iq[2 * n + 1]) / 2048.0 *
           std::polar(1.0, -2 * M_PI * std::fmod(offset_hz / 40e6 * double(n), 1.0));
  Complexes y;
  for (size_t t = 0; t * 40 / up < x.size(); t++) {
    std::complex<double> s = 0;
    for (size_t k = 0; k < 24 && k <= t * 40 / up; k++) s += h[t * 40 % up + up * k] * x[t * 40 / up - k];
    y.emplace_back(s * double(up) / sum);
  }
  return y;
}

// Both arithmetics give what the definition does, in both bands, at a channel's offset and at one that is not a whole
// 125 kHz (the oscillator made anew every block). The signal: tones all over the 40 MHz, a whole number of cycles of
// each to a block, so that the input's mean, which comes off, is nothing.
static void the_resampler_as_defined() {
  std::vector<int16_t> iq(2 * 320 * 64);
  for (size_t n = 0; n < iq.size() / 2; n++) {
    std::complex<double> s = 0;
    for (const int k : {-151, -88, -37, -5, 3, 14, 61, 93, 100, 139})  // (x 125 kHz)
      s += std::polar(700.0, 2 * M_PI * double((k + 320) * n % 320) / 320 + k * k);
    iq[2 * n] = int16_t(std::lround(s.real())), iq[2 * n + 1] = int16_t(std::lround(s.imag()));
  }
  for (const hdz::Band band : {hdz::Band::Wide, hdz::Band::Narrow})
    for (const double offset_hz : {-2e6, 1e6, 1e6 + 1234}) {
      const auto want = as_defined(iq, offset_hz, band);
      for (const Arithmetic a : {Arithmetic::Float, Arithmetic::Half}) {
        if (a == Arithmetic::Half && no_half()) continue;
        const auto y = resampled(hdz::Resampler(offset_hz, band, 0, a), iq, 8192, hdz::msps(band));
        CHECK(y.size() == want.size());
        if (g_verbose) std::printf("%s, %.4f MHz, %s: %.1f dB from the definition\n", hdz::band_name(band), offset_hz / 1e6,
                                   a == Arithmetic::Half ? "half floats" : "float", db_apart(y, want));
        CHECK(db_apart(y, want) < -60);
      }
    }
}

// Half gives Float's output within its rounding, and as near at any level: the gain's 150, its ceiling, a dead
// antenna's noise; in both bands, with the adapter's offset on the samples; both the same whatever the chunks, blocks
// cut anywhere among them; and an input at full scale stays inside a 16-bit float.
static void the_resampler_in_half_floats() {
  if (no_half()) return;
  for (const hdz::Mode *mode : {&hdz::k720p60, &hdz::k540p60})
    for (const double level : {150.0, 245.0, 10.0}) {
      hdztx::Options o;
      o.mode = mode;
      o.offset_hz = mode == &hdz::k720p60 ? 1e6 : -2e6;
      o.level = level;
      o.leak_a = {21, -13};
      hdztx::Transmitter tx(o);
      std::vector<int16_t> iq(2 * 200000);  // 5 ms
      tx.next(iq.data(), nullptr, iq.size() / 2);
      const int up = hdz::msps(mode->band);
      Complexes y[2];
      for (const Arithmetic a : {Arithmetic::Float, Arithmetic::Half}) {
        auto &whole = y[a == Arithmetic::Half] = resampled(hdz::Resampler(o.offset_hz, mode->band, 0, a), iq, 8192, up);
        for (const size_t chunk : {size_t(200000), size_t(7), size_t(321)})
          CHECK(same_bits(resampled(hdz::Resampler(o.offset_hz, mode->band, 0, a), iq, chunk, up), whole));
      }
      CHECK(y[1].size() == y[0].size());
      if (g_verbose) std::printf("%s, level %.0f: half floats %.1f dB from float\n", mode->name, level, db_apart(y[1], y[0]));
      CHECK(db_apart(y[1], y[0]) < -60);
    }
  // full scale, turning slowly, and its corners (the mixed samples are 1.4 times the range there)
  std::vector<int16_t> iq(2 * 20000);
  for (size_t i = 0; i < iq.size() / 2; i++) {
    const double a = 2 * M_PI * 30e3 * double(i) / 40e6;
    iq[2 * i] = int16_t(std::lround(32767 * std::cos(a))), iq[2 * i + 1] = int16_t(std::lround(32767 * std::sin(a)));
  }
  for (size_t i = 0; i < 2000; i++) iq[2 * i] = iq[2 * i + 1] = i < 1000 ? 32767 : -32768;
  const auto flt = resampled(hdz::Resampler(1e6, hdz::Band::Wide, 0, Arithmetic::Float), iq, 8192, 27);
  const auto half = resampled(hdz::Resampler(1e6, hdz::Band::Wide, 0, Arithmetic::Half), iq, 8192, 27);
  double worst = 0;
  for (size_t i = 0; i < flt.size(); i++) worst = std::max<double>(worst, std::abs(half[i] - flt[i]));
  if (g_verbose) std::printf("full scale: half floats at most %.3f from float (full scale: 16)\n", worst);
  CHECK(worst < 0.08);
  CHECK(hdz::Resampler(1e6, hdz::Band::Wide, 0, Arithmetic::Half).arithmetic() == Arithmetic::Half);
  CHECK(hdz::Resampler(1e6, hdz::Band::Wide, 0, Arithmetic::Float).arithmetic() == Arithmetic::Float);
}

// The adapter's DC filter undone (resample.h): samples through a one-pole high pass at the measured corner, with the
// adapter's offset on them, come out of the resampler as they do without either, once the offset is known (the first
// millisecond): 31 to 33 dB under the signal, which is the 3 kHz either side of the DC that stay out, where the filter
// takes 22 to 24. In both arithmetics and bands, the same for any chunks. After a hole of placeholders told as lost it
// starts anew: as good again within 0.4 ms (not told of it, it learns the offset and the filter's loss from them).
static void the_adapters_dc_filter_undone() {
  constexpr size_t kPairs = 200000, kHole = 120000, kHoleEnd = kHole + 8192;  // 5 ms
  hdztx::Options o;
  o.offset_hz = 1e6;
  hdztx::Transmitter tx(o);
  std::vector<int16_t> clean(2 * kPairs), filtered(2 * kPairs);
  tx.next(clean.data(), nullptr, kPairs);
  std::complex<double> followed = 0;
  for (size_t i = 0; i < kPairs; i++) {
    const std::complex<double> x(clean[2 * i], clean[2 * i + 1]);
    followed += (x - followed) * (2 * M_PI * hdz::kDcCornerHz / 40e6);
    const std::complex<double> y = x - followed + std::complex<double>(21 * 16, -13 * 16);
    filtered[2 * i] = int16_t(std::lround(y.real())), filtered[2 * i + 1] = int16_t(std::lround(y.imag()));
  }
  std::vector<int16_t> holed = filtered;
  uint32_t seed = 1;
  hdz::placeholders(&holed[2 * kHole], 2 * (kHoleEnd - kHole), seed);
  // the input in chunks of `chunk`, cut at the hole's ends; what comes out from input `from` to input `to`, against `want`'s
  const auto through = [&](const std::vector<int16_t> &iq, double corner_hz, hdz::Band band, Arithmetic a, size_t chunk, bool hole) {
    hdz::Resampler rs(o.offset_hz, band, corner_hz, a);
    hdz::Samples some;
    Complexes y;
    for (size_t at = 0, n; at < kPairs; at += n) {
      n = std::min(chunk, kPairs - at);
      for (const size_t end : {kHole, kHoleEnd})
        if (at < end) n = std::min(n, end - at);
      rs.process(&iq[2 * at], n, some, hole && at >= kHole && at < kHoleEnd);
      for (size_t i = 0; i < some.size(); i++) y.emplace_back(hdz::half_value(some.re[i]), hdz::half_value(some.im[i]));
    }
    return y;
  };
  for (const hdz::Band band : {hdz::Band::Wide, hdz::Band::Narrow})
    for (const Arithmetic a : {Arithmetic::Float, Arithmetic::Half}) {
      if (a == Arithmetic::Half && no_half()) continue;
      const Complexes want = through(clean, 0, band, a, 8192, false), left = through(filtered, 0, band, a, 8192, false);
      const Complexes undone = through(filtered, hdz::kDcCornerHz, band, a, 8192, false);
      const Complexes after = through(holed, hdz::kDcCornerHz, band, a, 8192, true);
      const auto db = [&](const Complexes &y, double from_ms, double to_ms) {
        const long f = long(from_ms * 1e3 * hdz::msps(band)), t = long(to_ms * 1e3 * hdz::msps(band));
        return db_apart(Complexes(y.begin() + f, y.begin() + t), Complexes(want.begin() + f, want.begin() + t));
      };
      const double hole_ms = double(kHoleEnd) / 40e3;
      if (g_verbose)
        std::printf("%s, %s: from the signal without the filter: left in %.1f dB, undone %.1f, from 0.4 ms after a hole %.1f\n",
                    hdz::band_name(band), a == Arithmetic::Half ? "half floats" : "float", db(left, 1, 4.9),
                    db(undone, 1, 4.9), db(after, hole_ms + 0.4, 4.9));
      CHECK(db(left, 1, 4.9) > -25 && db(undone, 1, 4.9) < -30 && db(after, hole_ms + 0.4, 4.9) < -30);
      for (const size_t chunk : {size_t(7), size_t(321)})
        CHECK(same_bits(through(holed, hdz::kDcCornerHz, band, a, chunk, true), after));
    }
}

// A bare carrier 800 Hz from the adapter's DC, as strong as the ADC takes: undoing the filter would make it 9 times that,
// and the FFT's sum of 1024 such samples is more than a 16-bit float holds (65504): it is held well under.
static void a_full_scale_carrier_at_the_dc() {
  std::vector<int16_t> iq(2 * 200000);
  for (size_t i = 0; i < iq.size() / 2; i++) {
    const std::complex<double> z = std::polar(32000.0, 2 * M_PI * 800 * double(i) / 40e6);
    iq[2 * i] = int16_t(z.real()), iq[2 * i + 1] = int16_t(z.imag());
  }
  for (const Arithmetic a : {Arithmetic::Float, Arithmetic::Half}) {
    if (a == Arithmetic::Half && no_half()) continue;
    hdz::Resampler rs(1e6, hdz::Band::Wide, hdz::kDcCornerHz, a);
    hdz::Samples y;
    rs.process(iq.data(), iq.size() / 2, y);
    float most = 0;
    for (size_t i = 0; i < y.size(); i++) most = std::max(most, std::hypot(hdz::half_value(y.re[i]), hdz::half_value(y.im[i])));
    if (g_verbose) std::printf("a full-scale carrier at the DC: %.1f of 16 at most\n", most);
    CHECK(most > 16 && most * 1024 < 50000);
  }
}

// Placeholders for lost samples are told to the front end by where they come out of the resampler, which works in blocks
// of 320 inputs and hands on some of the samples before them with them (frontend.h push_sync, LostSpan): the symbols
// that hold them are not heard, and no others, wherever they lie in its blocks. So the same symbols of a signal are lost
// whether it is taken from its first sample on or from a later one.
static void lost_samples_are_told_by_their_place() {
  constexpr size_t kPairs = 440000, kLost = 1200;  // 11 ms, a lock being found in 8; 0.8 of a symbol
  hdztx::Options o;
  o.offset_hz = 1e6;
  hdztx::Transmitter tx(o);
  std::vector<int16_t> iq(2 * kPairs);
  tx.next(iq.data(), nullptr, kPairs);
  int more_than_one = 0;
  for (size_t at = 400000; at < 401600; at += 200) {
    std::vector<int16_t> holed = iq;
    uint32_t seed = 1;
    hdz::placeholders(&holed[2 * at], 2 * kLost, seed);
    const auto lost_from = [&](size_t first) {
      hdz::FrontEnd fe(o.offset_hz);
      hdz::Resampler rs(o.offset_hz);
      hdz::Samples y;
      std::vector<hdz::EqIn> out;
      const auto give = [&](size_t from, size_t to, bool lost) {
        const hdz::LostSpan span = rs.process(&holed[2 * from], to - from, y, lost);
        fe.push_sync(y, out, nullptr, span);
      };
      give(first, at, false), give(at, at + kLost, true), give(at + kLost, kPairs, false);
      CHECK(fe.status().locked);
      return std::count_if(out.begin(), out.end(), [](const hdz::EqIn &e) { return e.kind == hdz::EqIn::Symbol && !e.heard; });
    };
    const auto lost = lost_from(0);
    CHECK(lost == 1 || lost == 2);
    more_than_one += lost > 1;
    for (const size_t first : {size_t(100), size_t(200), size_t(319)}) CHECK(lost_from(first) == lost);
  }
  CHECK(more_than_one > 0 && more_than_one < 8);
}

// The FFT in both arithmetics (fft.h) against the transform's definition in doubles, at a quiet input's level and a
// loud one's.
static void the_fft() {
  constexpr int N = hdz::N;
  std::vector<std::complex<double>> turn(N);
  for (int i = 0; i < N; i++) turn[size_t(i)] = std::polar(1.0, -2 * M_PI * i / N);
  uint32_t seed = 1;
  const auto next = [&] { return double(int32_t(seed = seed * 1664525u + 1013904223u)) / 2147483648.0; };
  for (const double level : {0.02, 1.0, 16.0}) {
    std::vector<float> re(N), im(N), tr(N), ti(N);
    std::vector<uint16_t> hr(N), hi(N), ur(N), ui(N);
    for (int i = 0; i < N; i++) {  // (numbers a 16-bit float holds: 10 bits of the level)
      re[i] = float(std::round(next() * 1024) / 1024 * level), im[i] = float(std::round(next() * 1024) / 1024 * level);
      hr[i] = hdz::Eight16::from(re[i]), hi[i] = hdz::Eight16::from(im[i]);
    }
    Complexes want(N);
    for (int k = 0; k < N; k++) {
      std::complex<double> s = 0;
      for (int i = 0; i < N; i++) s += std::complex<double>(hdz::half_value(hr[i]), hdz::half_value(hi[i])) * turn[size_t(i * k % N)];
      want[k] = s;
    }
    for (int i = 0; i < N; i++) re[i] = hdz::half_value(hr[i]), im[i] = hdz::half_value(hi[i]);
    Complexes got(N);
    const auto apart = [&](const char *what, double most) {
      if (g_verbose) std::printf("FFT, level %.2f, %s floats: %.1f dB from the definition\n", level, what, db_apart(got, want));
      CHECK(db_apart(got, want) < most);
    };
    hdz::fft1024(re.data(), im.data(), tr.data(), ti.data());
    for (int k = 0; k < N; k++) got[k] = {tr[k], ti[k]};
    apart("32-bit", -120);
    if (no_half()) continue;
    hdz::fft1024(hr.data(), hi.data(), ur.data(), ui.data());
    for (int k = 0; k < N; k++) got[k] = {hdz::half_value(ur[k]), hdz::half_value(ui[k])};
    apart("16-bit", -58);
  }
}

static const TestCase kCases[] = {
    KP_CASE(a_half_floats_range),
    KP_CASE(the_resampler_as_defined),
    KP_CASE(the_resampler_in_half_floats),
    KP_CASE(the_adapters_dc_filter_undone),
    KP_CASE(a_full_scale_carrier_at_the_dc),
    KP_CASE(lost_samples_are_told_by_their_place),
    KP_CASE(the_fft),
};

int main(int argc, char **argv) {
  for (int i = 1; i < argc; i++) g_verbose |= std::strcmp(argv[i], "-v") == 0;
  run_cases(kCases, argc, argv);
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
