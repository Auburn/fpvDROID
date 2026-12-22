// kp_line_clock_tests: how evenly the picture's lines lie (ctest: "line_clock.*"): an upright edge through the decoder,
// on a steady signal, with the levels sliding, and where the transmitter's line timing steps (line_clock.h). What it
// shares with the decoder's other test programs is in decoder_tests.h.
//
//   kp_line_clock_tests              every case; exits 1 if any fails
//   kp_line_clock_tests NAME...      those cases alone (--list: their names), as ctest runs them: an entry a case
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <vector>

#include "cases.h"
#include "decoder_tests.h"
#include "video.h"

// A picture with one upright edge, 30 us into every line, between two greys.
static Signal upright_edge(double seconds, const std::function<double(int64_t)> &late = on_the_grid) {
  return video(seconds, late, [](Signal &s, int64_t, double start) {
    s.put(start + 30 * kUs, start + kNtscTv.pic1 * kUs, 4.f);
  }, kNtscTv, Edges::exact);
}
// Where a row of it has its edge: the pixel (a fraction of one) half way between the greys that row has.
static double edge_of(const Picture &p, int row) {
  const uint8_t *px = p.px.data() + static_cast<size_t>(row) * 720 * 4;
  const auto grey = [&](int from, int to) {
    double sum = 0;
    for (int x = from; x < to; x++) sum += px[x * 4 + 1];
    return sum / (to - from);
  };
  const double half = (grey(100, 200) + grey(400, 600)) / 2;
  int x = 200;
  while (x < 399 && px[(x + 1) * 4 + 1] < half) x++;
  const double a = px[x * 4 + 1], b = px[(x + 1) * 4 + 1];
  return b > a ? x + (half - a) / (b - a) : x;
}
// (in black and white: a signal this clean has nothing in its burst's place but the edges' own ripple)
static std::vector<Picture> grey_frames_of(const Signal &s, bool comb) {
  DecoderOpts o;
  o.colour = false;
  PictureOpts p;
  p.comb = comb;
  return frames_of(s, p, nullptr, o);
}

// An upright edge comes out upright, on a steady signal and on one whose levels slide down and up again in every
// field: with the comb filter, whose lines are timed by their own levels (LineClock::began), to a tenth of a pixel.
// Taken where the hsyncs crossed the kept threshold, on whole samples, and six tenths of the way to each, the lines lay
// up to half a pixel apart, and 1.2 with the levels sliding.
static void an_upright_edge_is_straight() {
  struct Case { bool comb; double depths, most; };
  const Signal plain = upright_edge(0.7);
  for (const Case &c : {Case{true, 0, 0.05}, {true, 0.85, 0.15}, {false, 0, 0.2}, {false, 0.85, 0.8}}) {
    const std::vector<Picture> f = grey_frames_of(moved(plain, sliding(c.depths * (kBlank - kTip))), c.comb);
    double lo = 1e9, hi = -1e9;
    for (size_t i = 10; i < f.size(); i++)
      for (int row = 8; row < 476; row++) {
        const double x = edge_of(f[i], row);
        lo = std::min(lo, x), hi = std::max(hi, x);
      }
    const bool ok = f.size() > 30 && hi - lo < c.most;
    CHECK(ok);
    if (shown(ok))
      std::fprintf(stderr, "  comb %d, levels %.2f depths down and up a field: %zu pictures, the edge from %.2f to "
                   "%.2f px\n",
                   c.comb, c.depths, f.size(), lo, hi);
  }
}

// A transmitter whose line timing steps has its picture back in its place within some lines, for all that the grid
// goes only a little of the way to each hsync (LineClock::follow): it is told from noise by one hsync after another
// being off the same way. In small steps alone, up to 160 lines were more than a pixel off.
static void a_step_is_followed_within_lines() {
  for (const double us : {0.5, 1.5, 4.0, -0.5, -4.0}) {
    const std::vector<Picture> f =
        grey_frames_of(upright_edge(0.7, [us](int64_t line) { return line >= 5350 ? us * kUs : 0.0; }), true);
    CHECK(f.size() > 30);
    if (f.size() <= 30) return;
    const double place = edge_of(f[10], 240);
    int off = 0;
    for (size_t i = 10; i < f.size(); i++)
      for (int row = 8; row < 476; row += 2) off += std::fabs(edge_of(f[i], row) - place) > 1;  // (a line is two rows)
    const bool ok = off <= 12;
    CHECK(ok);
    if (shown(ok)) std::fprintf(stderr, "  a step of %+.1f us: %d lines more than a pixel off\n", us, off);
  }
}

// So weak a signal that the fold holds its lines (line_hold.h): a line's hsync moves nothing then, it is only counted,
// near enough to where it is due, and enough of them end the hold. The same ones count with the comb filter as without:
// where they began is not read off the noisy signal (Decoder::on_hsync). Read there, late ones came out later still: a
// tenth of a faint recording's no longer counted, and its hold did not end where it had before. (Within a few: the
// lines before the hold begins are followed, and not to the same place.)
static void held_lines_count_alike_with_the_comb_filter() {
  for (const Tv *tv : kBothTv) {
    const Signal s = faded(video(1.0, on_the_grid, nullptr, *tv), 0, 1.0, 0.7f, 2.f);
    const DecoderStats without = decode(s), with = watched(s, PictureOpts{.comb = true}).st;
    const bool ok = without.holding && with.holding && without.holds == 1 && with.holds == 1 &&
                    without.lines_locked > 1000 && with.lines_locked + 10 >= without.lines_locked &&
                    with.lines_locked <= without.lines_locked + 10;
    CHECK(ok);
    if (shown(ok))
      std::fprintf(stderr, "  %s, held: %llu lines of %llu found their hsync, with the comb filter %llu\n",
                   tv->std.name, (unsigned long long)without.lines_locked, (unsigned long long)without.lines,
                   (unsigned long long)with.lines_locked);
  }
}

// Every case, in the order they are run in (cases.h; ctest has an entry for each: native/CMakeLists.txt).
static const TestCase kCases[] = {
    KP_CASE(an_upright_edge_is_straight),
    KP_CASE(a_step_is_followed_within_lines),
    KP_CASE(held_lines_count_alike_with_the_comb_filter),
};

int main(int argc, char **argv) {
  run_cases(kCases, argc, argv);
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
