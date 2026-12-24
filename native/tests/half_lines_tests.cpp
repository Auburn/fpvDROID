// The comb filter's lines in 16-bit floats (line_separator.cpp, lanes.h) against those in 32-bit, through the decoder
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "decoder_tests.h"
#include "filter_colour.h"
#include "half.h"
#include "line_separator.h"
#include "rings.h"

// The comb filter's passes over a line in 16-bit floats (DecoderOpts::half_floats; an arm64 core with the arithmetic
// only: elsewhere there is nothing to compare) draw what those in 32-bit draw, but for a level here and there
// (measured: one at the most, 0.21 to 0.28 RMS): in colour and in grey, with a noisy signal's calm colour and
// rolled-off brightness, upside down, and with the noise filter on (noise_filter.h), which there has something to do:
// it draws another picture than without. (Both get the same discriminator output, so only the lines are compared. Sized
// by the channel filter (filter_colour.h): kp_weak_signal_tests, the_colour_is_evened_out_behind_the_filter.)
static void lines_in_16_bit_floats_are_the_32_bit_ones() {
  if (!half::cpu_has_fp16()) {
    if (shown(true)) std::fprintf(stderr, "  no 16-bit float arithmetic on this machine: its lines are not compared\n");
    return;
  }
  for (const Tv *tv : kBothTv) {
    // colour bars whose brightness has detail in and under the colour band, another on every line
    Signal colour = bar_video(*tv, 0.3);
    for (size_t i = 0; i < colour.d.size(); i++)
      if (colour.d[i] > 0.9f) colour.d[i] += static_cast<float>(0.3 * std::sin(0.31 * i) + 0.2 * std::sin(1.13 * i));
    Signal down = colour;
    for (float &v : down.d) v = -v;
    const Signal grey = moving_stripes(0.3, *tv), noisy = faded(colour, 0, 0.3, 1.f, tv->v_switch ? 0.4f : 0.7f);
    const Signal speckled = faded(colour, 0, 0.3, 1.f, 0.1f);  // (the colour's noise shows, the sync reads clean)
    struct Case {
      const char *name;
      const Signal &s;
      bool noise_filter = false;
    } cases[] = {{"colour", colour}, {"upside down", down}, {"grey", grey}, {"noisy", noisy},
                 {"noise filter", speckled, true}, {"noise filter, noisy", noisy, true}};
    for (const Case &c : cases) {
      DecoderOpts o;
      const PictureOpts pic{.comb = true, .noise_filter = c.noise_filter};
      const Watched in16 = watched(c.s, pic, nullptr, o);
      if (c.noise_filter) CHECK(!same_pictures(in16.pics, watched(c.s, kComb, nullptr, o).pics, 0, 2));
      o.half_floats = false;
      const Watched in32 = watched(c.s, pic, nullptr, o);
      CHECK(in16.st.colour == in32.st.colour && in16.pics.size() == in32.pics.size() && !in16.pics.empty());
      if (in16.pics.size() != in32.pics.size() || in16.pics.empty()) continue;
      const std::vector<uint8_t> &a = in16.pics.back().px, &b = in32.pics.back().px;
      double sum = 0;
      int most = 0;
      for (size_t i = 0; i < a.size(); i++) {
        const int d = std::abs(a[i] - b[i]);
        sum += d * d;
        most = std::max(most, d);
      }
      const double rms = std::sqrt(sum / static_cast<double>(a.size()));
      const bool ok = rms < 0.4 && most <= 2;
      CHECK(ok);
      if (shown(ok))
        std::fprintf(stderr,
                     "  lines in 16-bit floats, %s, %s (colour %s, sync snr %.0f): %.3f levels RMS from the 32-bit "
                     "ones, %d at the most\n",
                     tv->std.name, c.name, in16.st.colour ? "on" : "off", static_cast<double>(in16.st.sync_snr), rms,
                     most);
    }
  }
}

// What a row leaves for the rows below it and the next field's (a noisy signal's colour cells, the noise filter's row
// above) is a number, whatever the line was: a field of lines from one end of the discriminator's range to the other, at
// levels a hundredth of a sync apart, as a signal that is all but gone may have them, leaves nothing in the pictures ten
// fields on: they are those of a separator that never had it. (In 16-bit floats, whose largest is 65504, such a line's
// colours ran over in the comb, and what came of it stood in the picture for good, a strip from top to bottom. Elsewhere
// this passes as it is.)
static void a_line_at_no_levels_leaves_nothing_behind() {
  constexpr int kW = 720, kRows = 40, kFields = 14, kBad = 2;
  constexpr double kLine = 1280;
  const bool half = half::cpu_has_fp16();
  for (const bool calm : {true, false}) {
    // the last field's rows, with field kBad's lines as bad as said or as good as the others
    const auto last_rows = [&](bool bad) {
      const FilterColour filter(kFs);
      const std::unique_ptr<LineSeparator> sep = LineSeparator::make(filter, half);
      sep->set_std(kNtsc);
      SampleRings R;
      std::vector<uint32_t> rows(static_cast<size_t>(kW) * kRows, 0);
      Noise nz{0x2545f4914f6cdd1dull};
      const double sub = 2 * M_PI * kNtsc.fsc / kFs;
      std::vector<float> d(static_cast<size_t>(kLine));
      int64_t line = 0;
      const auto put = [&](bool off) {
        for (float &x : d) {
          const double at = static_cast<double>(&x - d.data()) + static_cast<double>(R.n);
          const double v = 1.5 + 0.6 * std::cos(sub * at + 0.7) + nz.normal2(0.1).first;
          x = static_cast<float>(off ? (std::cos(sub * at) > 0 ? 10 : -10) : v);
        }
        R.put_raw(d.data(), d.size());
        R.n = R.w;
      };
      put(false);
      for (int f = 0; f < kFields; f++)
        for (int k = 0; k < kRows; k++, line++) {
          const bool off = bad && f == kBad;
          put(off);
          const BrightnessScale scale = off ? BrightnessScale{+1, 1, 0.05f} : BrightnessScale{+1, 0, 5};
          sep->take(R, static_cast<double>(line) * kLine + 40, {f % 2, k, 1, static_cast<uint64_t>(f + 1)}, scale);
          LineColour c{.on = true, .phase = 0.3, .size = 0.5f, .calm = {}, .noise = {1, off ? 6.f : 0.0004f}};
          if (calm) c.calm = {0.1f, 3}, c.noise.power = off ? 6.f : 0.1f;
          sep->refer(c);
          if (k > 0) sep->draw(&rows[static_cast<size_t>(k - 1) * kW], BlackWhite{});
        }
      return rows;
    };
    const std::vector<uint32_t> want = last_rows(false), got = last_rows(true);
    int most = 0;
    for (size_t i = 0; i < want.size(); i++)
      for (int k = 0; k < 24; k += 8)
        most = std::max(most, std::abs(static_cast<int>(want[i] >> k & 255) - static_cast<int>(got[i] >> k & 255)));
    CHECK(most <= 8);
    if (shown(most <= 8))
      std::fprintf(stderr, "  a field of lines at no levels, %s, %s-bit floats: ten fields on at most %d levels off\n",
                   calm ? "a noisy signal's colour" : "the noise filter", half ? "16" : "32", most);
  }
}

int main() {
  lines_in_16_bit_floats_are_the_32_bit_ones();
  a_line_at_no_levels_leaves_nothing_behind();
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
