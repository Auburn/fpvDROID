// The comb filter's lines in 16-bit floats (line_separator.cpp, lanes.h) against those in 32-bit, through the decoder
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "decoder_tests.h"
#include "half.h"

// The comb filter's passes over a line in 16-bit floats (DecoderOpts::half_floats; an arm64 core with the arithmetic
// only: elsewhere there is nothing to compare) draw what those in 32-bit draw, but for a level here and there
// (measured: one at the most, two with the noise filter on a noisy PAL signal, 0.18 to 0.24 RMS): in colour and in grey, with a noisy signal's calm colour and
// rolled-off brightness, upside down, in a row whose width is no multiple of eight, and with the noise filter on
// (noise_filter.h), which there has something to do: it draws another picture than without. (Both get the same
// discriminator output, so only the lines are compared. Sized by the channel filter (filter_colour.h):
// kp_weak_signal_tests, the_colour_is_evened_out_behind_the_filter.)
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
      int width;
      bool noise_filter = false;
    } cases[] = {{"colour", colour, 720}, {"colour, 717 wide", colour, 717}, {"upside down", down, 720},
                 {"grey", grey, 720}, {"grey, 717 wide", grey, 717}, {"noisy", noisy, 720},
                 {"noise filter", speckled, 720, true}, {"noise filter, 717 wide", speckled, 717, true},
                 {"noise filter, noisy", noisy, 720, true}};
    for (const Case &c : cases) {
      DecoderOpts o;
      o.width = c.width;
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

int main() {
  lines_in_16_bit_floats_are_the_32_bit_ones();
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
