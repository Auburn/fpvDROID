// kp_line_clock_tests: how evenly the picture's lines lie (ctest: "line_clock.*"): an upright edge through the decoder,
// on a steady signal, with the levels sliding, and where the transmitter's line timing steps (line_clock.h); and a weak
// signal's, whose lines the hold carries (line_hold.h). What it
// shares with the decoder's other test programs is in decoder_tests.h.
//
//   kp_line_clock_tests              every case; exits 1 if any fails
//   kp_line_clock_tests NAME...      those cases alone (--list: their names), as ctest runs them: an entry a case
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <utility>
#include <vector>

#include "cases.h"
#include "decoder_tests.h"
#include "line_clock.h"
#include "stray_run.h"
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

// The less an hsync is worth, the less of the way the grid goes to one, and the period with it (LineClock::follow, by
// itself); but for the first ones after an acquisition, which have the grid to find.
static void the_grid_goes_less_to_an_hsync_worth_less() {
  constexpr double kOff = 0.1 * kUs;  // (an hsync this late, samples: too little for a step)
  const auto goes = [](double trust, int hsyncs) {  // ... how far, after so many on the grid
    LineClock clock(kFs);
    for (int n = 0; n < hsyncs; n++) clock.follow(0, 0, 4.7 * kUs, kT, trust);
    const LineClock::Step s = clock.follow(kOff, 0, 4.7 * kUs, kT, trust);
    return std::pair{s.start / kOff, (s.T - kT) / kOff};
  };
  const auto near = [](std::pair<double, double> s, double a) {
    return std::fabs(s.first - a) < 1e-6 && std::fabs(s.second - a * a / 4) < 1e-6;
  };
  CHECK(near(goes(1, 5000), 1.0 / 16) && near(goes(0.5, 5000), 1.0 / 64) && near(goes(0, 5000), 4.0 / 5001));
  CHECK(near(goes(0, 40), 4.0 / 41) && near(goes(1, 40), 4.0 / 41));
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

// Held through a weak stretch, the grid goes only a little of the way to what each look at the fold has, and still
// follows a camera whose crystal is not the one the line period was measured on (held_clock.h): the picture is
// where it belongs a second into the stretch, to 2 pixels (0.15 us), with lines 10 and 40 parts in a million longer
// or shorter from where it begins, and with the same ones. (With the period held still, 10 put it 18 pixels to the
// side.)
static void a_held_grid_follows_another_crystal() {
  constexpr double kWeak = 0.6, kEnd = 2.1;
  double place = 0;  // (with the same crystal, the first)
  for (const double ppm : {0.0, 10.0, -40.0, 40.0}) {
    const int64_t from = static_cast<int64_t>(kWeak * 1e6 / kNtscTv.line_us);
    const Signal s = upright_edge(kEnd, [&](int64_t line) {
      return line > from ? static_cast<double>(line - from) * kNtscTv.line_us * kUs * ppm * 1e-6 : 0.0;
    });
    DecoderOpts o;
    o.colour = false;
    const Watched w = watched(faded(s, kWeak, kEnd, 0.5f, 1.2f), PictureOpts{.comb = true}, nullptr, o, kLateCoasted);
    // the mean picture of the last half second, row by row
    const size_t n = w.pics.size(), back = std::min<size_t>(n, 28);
    std::vector<double> sum(720 * 480, 0.0);
    for (size_t i = n - back; i < n; i++)
      for (size_t k = 0; k < sum.size(); k++) sum[k] += w.pics[i].px[k * 4 + 1];
    Picture mean;
    mean.px.assign(720 * 480 * 4, 0);
    for (int x = 0; x < 720; x++) {
      double column = 0;
      for (int row = 40; row < 440; row++) column += sum[static_cast<size_t>(row) * 720 + x];
      mean.px[static_cast<size_t>(x) * 4 + 1] =
          static_cast<uint8_t>(std::lround(column / (400.0 * static_cast<double>(back))));
    }
    const double at = edge_of(mean, 0);
    if (ppm == 0) place = at;
    const bool ok = w.st.holding && w.st.rephases == 0 && back == 28 && std::fabs(at - place) < 2;
    CHECK(ok);
    if (shown(ok))
      std::fprintf(stderr,
                   "  held, lines %+.0f ppm longer: the edge at %.2f px (%.2f with the same ones), %llu re-phases\n",
                   ppm, at, place, (unsigned long long)w.st.rephases);
  }
}

// Where the decoder has the held grid itself (DecoderStats::grid), against the lines as they were sent: a signal
// shrunk to `left` of its size with noise of sd MHz from 0.6 s on, its lines ppm longer from there. From a second
// after that:
struct Held {
  double rms = 0, most = 0;  // us off
  uint64_t rephases = 0;
};
static Held held_grid(double ppm, float left, float sd) {
  constexpr double kWeak = 0.6, kEnd = 2.6;
  const double T = kNtscTv.line_us * kUs, longer = 1 + ppm * 1e-6;
  const double from = std::floor(kWeak * kFs / T);
  const Signal s = faded(video(kEnd, [&](int64_t line) {
    return static_cast<double>(line) > from ? (static_cast<double>(line) - from) * T * (longer - 1) : 0.0;
  }, nullptr), kWeak, kEnd, left, sd);
  DecoderOpts o;
  o.colour = false;
  FrontEnd fe(kFs, 0, [](const Frame &) {}, o);
  Held h;
  double steady = 0;  // (the grid lies a fixed little behind the lines: where it had them before)
  int n = 0, m = 0;
  feed(fe, s, [&](size_t at) {
    const double g = fe.stats().grid, t = static_cast<double>(at) / kFs;
    if (!(g > 0)) return;
    const double lines = g < from * T ? g / T : from + (g - from * T) / (T * longer),
                 us = std::remainder(lines, 1.0) * kNtscTv.line_us;
    if (t > 0.3 && t < kWeak - 0.05) steady += (us - steady) / ++m;
    if (t < kWeak + 1) return;
    h.rms += (us - steady) * (us - steady), h.most = std::max(h.most, std::fabs(us - steady)), n++;
  });
  h.rms = std::sqrt(h.rms / n), h.rephases = fe.stats().rephases;
  return h;
}

// A held grid lies still: the steps it goes in to where each look has the hsync get as small as the mean of them all
// (held_clock.h), and are larger again only where that is not where the lines are. On a steady signal it is within
// 0.015 us of the lines, rms (0.008; 0.038 in steps of a sixteenth throughout). And on one so faint that a look
// hardly shows the hsync, from another camera at that, its lines 25 ppm longer, within 0.3 (0.12 to 0.21, by how it is
// compiled: which looks show it is a matter of the last digits). (With such looks
// left out of the count of what the grid is off by, it settled 3 us to the side for good.)
static void a_held_grid_lies_still_where_the_lines_are() {
  const Held steady = held_grid(0, 0.5f, 1.6f), faint = held_grid(25, 0.3f, 4);
  const bool ok =
      steady.rms < 0.015 && steady.rephases == 0 && faint.rms < 0.3 && faint.most < 0.6 && faint.rephases == 0;
  CHECK(ok);
  if (shown(ok))
    std::fprintf(stderr,
                 "  a held grid: %.4f us off the lines (rms), %.3f at the most; on a faint signal with lines 25 ppm "
                 "longer %.3f, %.2f\n",
                 steady.rms, steady.most, faint.rms, faint.most);
}

// Not held, in noise in which one line in six misses its hsync, the grid keeps to the lines all the same, for what its
// pulses are worth (LineHold::trust): within 0.11 us at the most (0.07; 0.16 with each worth as much as a clean one's).
static void a_noisy_grid_keeps_to_the_lines() {
  const Held h = held_grid(0, 1.0f, 1.6f);
  const bool ok = h.most < 0.11 && h.rephases == 0;
  CHECK(ok);
  if (shown(ok)) std::fprintf(stderr, "  a noisy grid: %.4f us off the lines (rms), %.3f at the most\n", h.rms, h.most);
}

// Nor is a held grid moved by pulses that are no hsyncs (Decoder::on_hsync). Six of an hsync's length nearly a line
// apart come up now and then, in noise or by something in the picture: a faint signal with nine such in a row, every
// one a microsecond further along its line, in place of the lines' own hsyncs, ten times over: the grid stays. (By
// six of them to 3 % of a line, as it is for a period that is not known, it went with them every time.) And none by
// noise alone, in 5 s each of two faintnesses. A signal that has really moved is still found (weak_signal_tests:
// a_block_missing_from_a_weak_signal).
static void stray_pulses_move_no_held_grid() {
  const Signal clean = video(5.0, on_the_grid, nullptr);
  const auto count = [](const char *what, const Signal &s) {
    const DecoderStats st = decode(s);
    const bool ok = st.rephases == 0 && st.acquisitions == 1 && st.holds >= 1;
    CHECK(ok);
    if (shown(ok))
      std::fprintf(stderr, "  held, %s: %llu re-phases, %llu acquisitions, %llu of %llu lines found their hsync\n",
                   what, (unsigned long long)st.rephases, (unsigned long long)st.acquisitions,
                   (unsigned long long)st.lines_locked, (unsigned long long)st.lines);
  };
  Signal s = faded(clean, 0.4, 5.0, 0.5f, 1.2f);
  const auto faint = [](float level) { return 0.5f + 0.5f * (level - 0.5f); };
  for (int run = 0; run < 10; run++)
    for (int i = 0; i < 9; i++) {
      const double start = (20000 + 5000 * run + i) * kNtscTv.line_us * kUs, at = start + (30 + i) * kUs;
      s.put(start - kUs, start + 8 * kUs, faint(kBlank));
      s.put(at - 3 * kUs, at + 8 * kUs, faint(kBlank));
      s.put(at, at + 4.7 * kUs, faint(kTip));
    }
  count("nine strays in a row, ten times", s);
  count("noise of 1.6 MHz", faded(clean, 0.4, 5.0, 0.5f, 1.6f));
  count("noise of 2.4 MHz", faded(clean, 0.4, 5.0, 0.5f, 2.4f));
}

// What a run of strays has to be for the grid to go there (stray_run.h, by itself): six of them, each a line after the
// one before to 3 % of a line, with four lines and more without an hsync; and while the hold has the lines at a known
// period twelve, to 0.3 us. (By 8 to 0.6 us a weak flight's grid went 4 us to the side now and then.)
static void a_run_of_strays_is_long_and_even_enough() {
  // the how-manyth of `count` strays, each `late` us later than a line after the one before, says the grid is to go (0: none)
  const auto says = [](bool held, double late, int lines_missed = 20, int count = 40) {
    StrayRun run(kFs);
    for (int i = 0; i < lines_missed; i++) run.missed();
    for (int i = 0; i < count; i++)
      if (run.stray(1000 + i * (kT + late * kUs), kT, held)) return i + 1;
    return 0;
  };
  CHECK(says(false, 0) == 6 && says(false, 1.8) == 6 && says(false, -1.8) == 6 && says(false, 2.0) == 0);
  CHECK(says(false, 0, 4) == 6 && says(false, 0, 3) == 0);
  CHECK(says(true, 0) == 12 && says(true, 0.25) == 12 && says(true, -0.25) == 12 && says(true, 0.35) == 0);
  // one off the run begins another; so does what comes after samples were lost, or after a line's own hsync
  StrayRun run(kFs);
  for (int i = 0; i < 9; i++) run.missed();
  const auto five = [&](double from) {
    bool any = false;
    for (int i = 0; i < 5; i++) any |= run.stray(from + i * kT, kT, false);
    return any;
  };
  CHECK(!five(1000) && run.third(1000 + 5 * kT, kT) && !five(1000 + 5.5 * kT));
  run.cut();
  CHECK(!run.third(1000 + 10.5 * kT, kT) && !five(1000 + 10.5 * kT) && run.stray(1000 + 15.5 * kT, kT, false));
  run.clear();
  CHECK(run.lines_missed() == 0 && !five(1000 + 16.5 * kT) && !run.stray(1000 + 21.5 * kT, kT, false));
}

// Every case, in the order they are run in (cases.h; ctest has an entry for each: native/CMakeLists.txt).
static const TestCase kCases[] = {
    KP_CASE(an_upright_edge_is_straight),
    KP_CASE(a_step_is_followed_within_lines),
    KP_CASE(the_grid_goes_less_to_an_hsync_worth_less),
    KP_CASE(held_lines_count_alike_with_the_comb_filter),
    KP_CASE(a_held_grid_follows_another_crystal),
    KP_CASE(a_held_grid_lies_still_where_the_lines_are),
    KP_CASE(a_noisy_grid_keeps_to_the_lines),
    KP_CASE(stray_pulses_move_no_held_grid),
    KP_CASE(a_run_of_strays_is_long_and_even_enough),
};

int main(int argc, char **argv) {
  run_cases(kCases, argc, argv);
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
