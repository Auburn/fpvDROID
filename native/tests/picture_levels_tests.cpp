// kp_picture_levels_tests: the picture's black and white points (ctest: "picture_levels.*"). By themselves
// (picture_levels.h), on a line made here: the picture's own black and white, a range that only widens, a weak signal
// that keeps it but teaches nothing, the switch off and on again, and the colour left out of the measurement. And
// through the decoder, both drawers: the standard's white, and a camera's that is over it. Its checks and signals are
// decoder_tests.h's.
//
//   kp_picture_levels_tests              every case; exits 1 if any fails
//   kp_picture_levels_tests NAME...      those cases alone (--list: their names), as ctest runs them: an entry a case
#include <cmath>
#include <cstdio>

#include "cases.h"
#include "decoder_tests.h"
#include "picture_levels.h"
#include "rings.h"

// The same line over and over in a ring, its picture two levels side by side (a and b, in black-to-white units: 0 at
// blanking, 1 at the standard's white), with a subcarrier of size sub on top as the comb filter's ring has it, and the
// polarity sign.
struct LevelsBench {
  SampleRings R;
  PictureLevels pl;
  double ls;
  BrightnessScale scale{1, kBlank, 5};  // (blanking to white: any so many MHz)
  explicit LevelsBench(bool on = true) : pl(kFs) {
    pl.set_on(on);
    pl.set_std(kNtsc);
    R.n = SampleRings::kSize;
    ls = static_cast<double>(R.n - SampleRings::kLook + 16);
  }
  void paint(float a, float b, float sub = 0, float sgn = 1) {
    scale.sign = sgn;
    const double T = kNtscTv.line_us * kUs, w0 = kNtsc.window.start_us * kUs, w = kNtsc.window.width_us * kUs;
    for (size_t i = 0; i < R.luma.size(); i++) {
      const double x = std::fmod(static_cast<double>(i) - ls + 16 * T, T);
      const float y = x < w0 || x >= w0 + w ? 0.f : x < w0 + w / 2 ? a : b;
      const double sc = std::sin(2 * M_PI * kNtsc.fsc * static_cast<double>(i) / kFs);
      R.luma[i] = scale.at(y + sub * static_cast<float>(sc));
    }
  }
  // One line, clean (the signal fit to learn from) or not, and locked or not.
  void line(bool clean = true, bool locked = true) { pl.line(R, ls, scale, locked, clean); }
  // n updates' worth of lines (an update is every other line of kUpdateLines * 2)
  void run(int n, bool clean = true, bool locked = true) {
    for (int k = 0; k < 2 * PictureLevels::kUpdateLines * n; k++) line(clean, locked);
  }
  // as many updates' worth of lines as s seconds of NTSC
  static int updates_in(double s) {
    return static_cast<int>(std::ceil(s * 1e6 / kNtsc.T_us / (2 * PictureLevels::kUpdateLines)));
  }
};

// The levels got are those wanted, to within `within`.
static bool near(BlackWhite got, BlackWhite want, float within = 0.012f) {
  return std::fabs(got.black - want.black) <= within && std::fabs(got.white - want.white) <= within;
}

// The picture's darkest and brightest go to black and white; a picture of a narrow range is stretched no more than
// 1 / kMinSpan, and black is no higher than kBlackHi. Either polarity.
static void the_picture_gets_its_own_black_and_white() {
  struct Case {
    float a, b, sign, black, white;
  };
  constexpr float kTop = PictureLevels::kBlackHi, kSpan = PictureLevels::kMinSpan;
  for (const Case &c : {Case{0.1f, 0.85f, 1, 0.1f, 0.85f}, Case{0.1f, 0.85f, -1, 0.1f, 0.85f},
                        Case{-0.05f, 1.3f, 1, -0.05f, 1.3f}, Case{0.25f, 0.5f, 1, 0.25f, 0.25f + kSpan},
                        Case{0.45f, 0.55f, 1, kTop, kTop + kSpan}}) {
    LevelsBench b;
    b.paint(c.a, c.b, 0, c.sign);
    b.run(100);
    const BlackWhite d = b.pl.drawn();
    const bool ok = near(d, {c.black, c.white}) && d.gain() <= 1 / kSpan + 1e-3f;
    CHECK(ok);
    if (shown(ok))
      std::fprintf(stderr, "  picture %.2f / %.2f (sign %+.0f): black %.3f white %.3f (want %.2f, %.2f)\n", c.a, c.b,
                   c.sign, d.black, d.white, c.black, c.white);
  }
}

// The camera's range only widens: a brighter sky and a darker shadow within a tenth of a second, and a dull scene
// after them leaves it where it was. A single field brighter and darker does not widen it, nor does a picture seen
// while the signal is not clean, though the range is in use then. Lines whose hsync was not found teach nothing, and
// switched off it learns nothing and draws the standard's levels.
static void the_camera_range_only_widens() {
  LevelsBench b;
  b.paint(0.1f, 0.85f);
  b.run(100);
  b.paint(-0.05f, 1.3f);
  b.run(1);
  b.paint(0.1f, 0.85f);
  b.run(10);
  const bool flash = near(b.pl.drawn(), {0.1f, 0.85f});
  b.paint(-0.05f, 1.3f);
  b.run(LevelsBench::updates_in(0.1));
  const BlackWhite wide = b.pl.drawn();
  const bool out = wide.white >= 1.25f && wide.black <= -0.03f;
  b.paint(0.1f, 0.85f);
  b.run(2000);
  const bool kept = near(b.pl.drawn(), wide, 0.001f);
  b.paint(-0.09f, 1.45f);
  b.run(100, false);
  const bool unclean = near(b.pl.drawn(), wide, 0.001f);
  CHECK(flash && out && kept && unclean);
  if (shown(flash && out && kept && unclean))
    std::fprintf(stderr, "  a field's flash left alone %d, out in 0.1 s %d (black %.3f white %.3f), kept through a "
                 "dull scene %d (%.3f, %.3f), not by a picture of a signal that is not clean %d\n",
                 flash, out, wide.black, wide.white, kept, b.pl.drawn().black, b.pl.drawn().white, unclean);

  LevelsBench unlocked;
  unlocked.paint(0.1f, 0.85f);
  unlocked.run(500, true, false);
  LevelsBench off(false);
  off.paint(0.1f, 0.85f);
  off.run(500);
  CHECK(near(unlocked.pl.drawn(), {}, 0) && near(off.pl.drawn(), {}, 0) && off.pl.drawn().gain() == 1);
}

// On a weak signal (not clean: a noisy sync, or the hold carrying the lines) the learned range stays in use, and
// nothing is learned. Lines clean for less than an update at a time, between weak ones, teach nothing either.
static void a_weak_signal_keeps_the_range_but_teaches_nothing() {
  LevelsBench b;
  b.paint(0.1f, 0.85f);
  b.run(100);
  const bool learned = near(b.pl.drawn(), {0.1f, 0.85f});
  b.paint(-0.09f, 1.45f);  // (not learned: the signal is weak)
  b.run(200, false);
  const bool kept = near(b.pl.drawn(), {0.1f, 0.85f});
  // clean for half an update at a time, between weak lines: never an update
  for (int n = 0; n < 200; n++) {
    for (int k = 0; k < PictureLevels::kUpdateLines; k++) b.line();
    b.line(false);
  }
  const bool unmixed = near(b.pl.drawn(), {0.1f, 0.85f});
  CHECK(learned && kept && unmixed);
  if (shown(learned && kept && unmixed))
    std::fprintf(stderr, "  learned %d, kept in use %d, half an update not mixed in %d (%.3f, %.3f)\n", learned, kept,
                 unmixed, b.pl.drawn().black, b.pl.drawn().white);
}

// Auto levels switched off: the standard's levels at once, and nothing learned meanwhile; on again, the range as it
// was learned, back within kInS.
static void switched_off_and_on_again() {
  LevelsBench b;
  b.paint(0.1f, 0.85f);
  b.run(100);
  const bool learned = near(b.pl.drawn(), {0.1f, 0.85f});
  b.pl.set_on(false);
  b.line();
  const bool off_at_once = near(b.pl.drawn(), {}, 0) && b.pl.drawn().gain() == 1;
  b.paint(-0.09f, 1.45f);  // (not learned: off)
  b.run(100);
  const bool off = near(b.pl.drawn(), {}, 0) && near(b.pl.camera(), {0.1f, 0.85f});
  b.pl.set_on(true);
  b.paint(0.1f, 0.85f);
  b.run(1);
  const bool easing = b.pl.drawn().black > 0 && b.pl.drawn().black < 0.09f;
  b.run(LevelsBench::updates_in(PictureLevels::kInS));
  const bool back = near(b.pl.drawn(), {0.1f, 0.85f});
  CHECK(learned && off_at_once && off && easing && back);
  if (shown(learned && off_at_once && off && easing && back))
    std::fprintf(stderr, "  learned %d, off at once %d, nothing learned while off %d, eased in %d, back %d "
                 "(%.3f, %.3f)\n",
                 learned, off_at_once, off, easing, back, b.pl.drawn().black, b.pl.drawn().white);
}

// The comb filter's ring has the colour in with the brightness: each point is the mean over a subcarrier period,
// and a subcarrier a seventh of the range big moves the points by little.
static void the_colour_does_not_move_the_points() {
  LevelsBench b;
  b.paint(0.1f, 0.85f, 0.15f);
  b.run(100);
  const bool ok = near(b.pl.drawn(), {0.1f, 0.85f}, 0.03f);
  CHECK(ok);
  if (shown(ok))
    std::fprintf(stderr, "  with a subcarrier of 0.15: black %.3f white %.3f\n", b.pl.drawn().black,
                 b.pl.drawn().white);
}

// Through the decoder: black is at blanking and white where the standard has it (100 IRE over a sync of 40; PAL
// 700 mV over one of 300), both ways of drawing. A picture of that range comes out as sent, white as 255 and what is
// just under it not, and Auto levels leaves it as it is.
static void white_is_where_the_standard_has_it() {
  constexpr float kSent[4] = {0, 0.5f, 0.95f, 1};
  for (const Tv *tv : kBothTv) {
    const double q = (tv->pic1 - tv->pic0) / 4;
    const float white = tv->white * (kBlank - kTip);
    const Signal s = video(1.0, on_the_grid, [&](Signal &sg, int64_t, double start) {
      for (int k = 0; k < 4; k++)
        sg.put(start + (tv->pic0 + k * q) * kUs, start + (tv->pic0 + (k + 1) * q) * kUs, kBlank + kSent[k] * white);
    }, *tv);
    for (const bool comb : {false, true})
      for (const bool own : {false, true}) {
        const std::vector<Picture> f = frames_of(s, PictureOpts{.comb = comb, .auto_levels = own});
        CHECK(!f.empty());
        if (f.empty()) continue;
        double got[4], off = 0;
        for (int k = 0; k < 4; k++) {
          const double from = tv->pic0 + (k + 0.3) * q;
          got[k] = stretch(f.back(), from, from + 0.4 * q, tv->std).g;
          off = std::max(off, std::fabs(got[k] - 255 * kSent[k]));
        }
        const bool ok = off < 2;
        CHECK(ok);
        if (shown(ok))
          std::fprintf(stderr, "  %s, comb %d, own black and white %d: black %.0f, half %.0f, 95 %% %.0f, white %.0f "
                       "(at most %.1f off)\n", tv->std.name, comb, own, got[0], got[1], got[2], got[3], off);
      }
  }
}

// ... and a picture brighter than the standard's white (as a camera that overshoots it sends) keeps its highlights
// apart, both ways of drawing, within a second; with the standard's levels they are one white.
static void highlights_over_the_standard_white_are_kept() {
  constexpr float kWhite = kNtscTv.white * (kBlank - kTip);
  const Signal s = video(1.0, on_the_grid, [&](Signal &sg, int64_t, double start) {
    const double q = (kNtscTv.pic1 - kNtscTv.pic0) / 4;
    const float lv[4] = {0.05f, 0.4f, 1.1f, 1.3f};
    for (int k = 0; k < 4; k++)
      sg.put(start + (kNtscTv.pic0 + k * q) * kUs, start + (kNtscTv.pic0 + (k + 1) * q) * kUs, lv[k] * kWhite);
  });
  // the green of the pixel in the middle of quarter k of row 240 (grey: all three the same)
  const auto at = [](const Picture &p, int k) { return p.px[(240 * 720 + 90 + 180 * k) * 4 + 1]; };
  for (const bool comb : {false, true}) {
    PictureOpts p = comb ? kComb : PictureOpts{};
    const std::vector<Picture> fixed = frames_of(s, p);
    p.auto_levels = true;
    const std::vector<Picture> own = frames_of(s, p);
    CHECK(!fixed.empty() && !own.empty());
    if (fixed.empty() || own.empty()) continue;
    const Picture &f = fixed.back(), &o = own.back();
    const bool ok = at(f, 2) >= 250 && at(f, 3) >= 250 && at(o, 3) >= 245 && at(o, 2) + 25 <= at(o, 3) &&
                    at(o, 0) <= 20;
    CHECK(ok);
    if (shown(ok))
      std::fprintf(stderr, "  comb %d: fixed %d %d %d %d, own black and white %d %d %d %d\n", comb, at(f, 0), at(f, 1),
                   at(f, 2), at(f, 3), at(o, 0), at(o, 1), at(o, 2), at(o, 3));
  }
}

// Every case, in the order they are run in (cases.h; ctest has an entry for each: native/CMakeLists.txt).
static const TestCase kCases[] = {
    KP_CASE(the_picture_gets_its_own_black_and_white),
    KP_CASE(the_camera_range_only_widens),
    KP_CASE(a_weak_signal_keeps_the_range_but_teaches_nothing),
    KP_CASE(switched_off_and_on_again),
    KP_CASE(the_colour_does_not_move_the_points),
    KP_CASE(white_is_where_the_standard_has_it),
    KP_CASE(highlights_over_the_standard_white_are_kept),
};

int main(int argc, char **argv) {
  run_cases(kCases, argc, argv);
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
