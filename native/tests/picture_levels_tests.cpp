// kp_picture_levels_tests: the picture's black and white points (ctest: "picture_levels.*"). By themselves
// (picture_levels.h), on a line made here: the picture's own black and white, a range that only widens, a weak signal
// that keeps it but teaches nothing, the switch off and on again, the colour left out of the measurement, and the OSD's
// text and logo told from a bright window (passing_white.h, on numbers alone as well). And through the decoder, both
// drawers: the standard's white, a camera's that is over it, and the lines that are not seen. Its checks and signals
// are decoder_tests.h's.
//
//   kp_picture_levels_tests              every case; exits 1 if any fails
//   kp_picture_levels_tests NAME...      those cases alone (--list: their names), as ctest runs them: an entry a case
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <vector>

#include "cases.h"
#include "decoder_tests.h"
#include "passing_white.h"
#include "picture_levels.h"
#include "rings.h"

// The same line over and over in a ring, its picture two levels side by side (a and b, in black-to-white units: 0 at
// blanking, 1 at the standard's white) and every level between them in the middle, as a camera's has, with a
// subcarrier of size sub on top as the comb filter's ring has it, and the polarity sign.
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
      const float across = static_cast<float>(std::clamp((x - w0) / w * 3 - 1, 0., 1.));  // (the middle third)
      const float y = x < w0 || x >= w0 + w ? 0.f : a + (b - a) * across;
      const double sc = std::sin(2 * M_PI * kNtsc.fsc * static_cast<double>(i) / kFs);
      R.luma[i] = scale.at(y + sub * static_cast<float>(sc));
    }
  }
  // s seconds of a picture, field by field as the decoder tells of them (the lines that are seen): at(x, row) is its
  // brightness, x across the picture window (0..1), row down those lines (0..1).
  void show(double s, const std::function<double(double, double)> &at) {
    constexpr PictureWindow kWindow = kNtsc.window;
    const size_t from = static_cast<size_t>(ls + kWindow.start_us * kUs), rows = kWindow.lit_to - kWindow.lit_from;
    const size_t cnt = static_cast<size_t>(kWindow.width_us * kUs);
    scale.sign = 1;
    std::vector<float> picture(cnt * rows);
    for (size_t i = 0; i < picture.size(); i++)
      picture[i] = scale.at(static_cast<float>(at(static_cast<double>(i % cnt) / (kWindow.width_us * kUs),
                                                  (static_cast<double>(i / cnt) + 0.5) / static_cast<double>(rows))));
    for (int64_t field = std::llround(kNtscTv.fields(s)); field > 0; field--)
      for (size_t row = 0; row < rows; row++) {
        ring_put(R.luma.data(), R.mask, from, &picture[cnt * row], cnt);
        line();
      }
  }
  // One line, clean (the signal fit to learn from) or not, and locked or not.
  void line(bool clean = true, bool locked = true) { pl.line(R, ls, scale, locked, clean); }
  // n updates' worth of lines (an update is every other line of kUpdateLines * 2)
  void run(int n, bool clean = true, bool locked = true) {
    for (int k = 0; k < 2 * PictureLevels::kUpdateLines * n; k++) line(clean, locked);
  }
  // as many updates' worth of lines as are seen in s seconds of NTSC
  static int updates_in(double s) {
    return static_cast<int>(std::ceil(s * kNtsc.lit_lines_hz() / (2 * PictureLevels::kUpdateLines)));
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

// A flight's first picture as the flight controller sends it: the camera's, 0.08 to 0.8 of white, and over it the OSD
// in its own white: text (strokes of 0.3 us) all over, and a logo a third of the picture wide and an eighth high, its
// letters' strokes `stroke` us wide with as much between them, and a bar through them all.
static double under_an_osd(double x, double row, double stroke) {
  constexpr double kWhite = 1.22, kInk = 0.05;
  const double us = x * kNtsc.window.width_us, camera = 0.08 + 0.72 * (0.7 * row + 0.3 * x);
  if (x > 0.35 && x < 0.68 && row > 0.2 && row < 0.325) {
    if (row > 0.255 && row < 0.265) return kWhite;
    const double in = std::fmod(us, 2 * stroke), edge = 0.15;  // (the video's bandwidth: an edge takes so long)
    return in < edge ? camera + (kWhite - camera) * in / edge : in < stroke ? kWhite
         : in < stroke + edge ? kWhite + (camera - kWhite) * (in - stroke) / edge : camera;
  }
  if (std::fmod(row, 0.1) < 0.04 && std::fmod(us, 1.6) < 0.6) return std::fmod(us, 1.6) < 0.3 ? kWhite : kInk;
  return camera;
}

// The OSD's text and the Betaflight logo are not the camera's white, however bright: the range is the camera's from the
// first, in what is drawn as well.
static void the_osd_is_not_the_cameras_white() {
  LevelsBench b;
  b.show(1, [](double x, double row) { return under_an_osd(x, row, 1.1); });
  const bool ok = near(b.pl.camera(), {0.09f, 0.77f}, 0.04f) && near(b.pl.drawn(), b.pl.camera(), 0.001f);
  CHECK(ok);
  if (shown(ok))
    std::fprintf(stderr, "  under the logo: black %.3f white %.3f, drawn %.3f, %.3f\n", b.pl.camera().black,
                 b.pl.camera().white, b.pl.drawn().black, b.pl.drawn().white);
}

// A logo that does hold across the line (a bolder one, and one that is a solid white block, a quarter of the picture)
// is drawn with while it is up, 5 s, and white is the camera's again when it is gone, not with a jump: about half way
// back after 0.6 s, and there after 3. So it is the next time: after a change of battery, the signal gone for a second,
// and with the flight controller started again half a minute later, the signal there all along.
static void a_logo_goes_and_white_comes_back() {
  const auto camera = [](double x, double row) { return 0.08 + 0.72 * (0.7 * row + 0.3 * x); };
  const auto bold = [](double x, double row) { return under_an_osd(x, row, 3.5); };
  const auto block = [&](double x, double row) {
    return x > 0.1 && x < 0.9 && row > 0.1 && row < 0.4 ? 1.22 : camera(x, row);
  };
  for (const std::function<double(double, double)> &logo : {std::function<double(double, double)>(bold), {block}}) {
    LevelsBench b;
    for (int start = 0; start < 3; start++) {
      if (start == 1) b.run(LevelsBench::updates_in(PassingWhite::kUncleanS), false);
      if (start == 2) b.show(PassingWhite::kGoneS, camera);
      b.show(5, logo);
      const float up = b.pl.drawn().white, learned = b.pl.camera().white;
      b.show(PassingWhite::kBackS * 0.3, camera);
      const float left = (b.pl.drawn().white - learned) / (up - learned);
      b.show(PassingWhite::kBackS * 1.2, camera);
      const bool ok = up >= 1.05f && learned <= 0.82f && left > 0.4f && left < 0.6f &&
                      near(b.pl.drawn(), {0.09f, 0.77f}, 0.05f);
      CHECK(ok);
      if (shown(ok))
        std::fprintf(stderr, "  start %d: white with the logo up %.3f (the camera's %.3f), %.0f %% of it left after "
                     "0.6 s, then %.3f\n", start, up, learned, 100 * left, b.pl.drawn().white);
    }
  }
}

// What stands past a gap (1.2, over a picture that ends at 0.6) is the camera's once it has been there for kStaysS. No
// more than that is kept, however long it was there, and it fades over kGoneS; none is for a white that the camera has
// shown before; and a signal that is not clean costs little for a moment and all of it in kUncleanS. What is drawn goes
// to such a white at once if it is the first, up to it in a few updates, and back in kBackS.
static constexpr float kPicture = 0.6f, kPast = 1.2f;
static void a_white_is_the_cameras_once_it_has_stayed() {
  using P = PassingWhite;
  // s seconds of it (past: the brightest there is): is that the camera's at the end?
  const auto after = [](P &p, double s, float past = kPast, float camera = kPicture) {
    float white = 0;
    for (double t = 0; t < s; t += 0.25) white = p.learned(kPicture, past, camera, 0.25);
    return white == past && past > kPicture;
  };
  P once, kept, known, blinked, gone;
  const bool stays = !after(once, P::kStaysS - 0.25) && after(once, 0.25);
  after(kept, 10 * P::kStaysS);
  after(kept, P::kGoneS / 2, kPicture);
  const bool capped = !after(kept, P::kStaysS / 2 - 0.5) && after(kept, 1);
  after(known, 10 * P::kStaysS, 1.0f, 1.1f);
  const bool new_only = !after(known, P::kStaysS - 0.25, kPast, 1.1f);
  after(blinked, P::kStaysS - 1);
  blinked.unclean(0.01);
  const bool blink = !after(blinked, 0.75) && after(blinked, 0.5);
  after(gone, P::kStaysS - 1);
  gone.unclean(P::kUncleanS);
  const bool forgot = !after(gone, P::kStaysS - 0.25);
  CHECK(stays && capped && new_only && blink && forgot);
  if (shown(stays && capped && new_only && blink && forgot))
    std::fprintf(stderr, "  the camera's once it has stayed %d, no more kept than that %d, none for a white shown "
                 "before %d, through a moment's unclean signal %d, not through a second's %d\n", stays, capped,
                 new_only, blink, forgot);

  P d;
  const bool standard = d.drawn() == 1;
  d.draw(kPicture, 0.02);
  const bool first = d.drawn() == kPicture;
  for (int k = 0; k < 5; k++) d.draw(kPast, 0.02);
  const float up = d.drawn();
  for (double t = 0; t < P::kBackS; t += 0.02) d.draw(kPicture, 0.02);
  const float left = (d.drawn() - kPicture) / (up - kPicture);
  const bool ok = standard && first && up > 1.15f && up <= kPast && left > 0.08f && left < 0.12f;
  CHECK(ok);
  if (shown(ok))
    std::fprintf(stderr, "  drawn: the standard's at first %d, the first white at once %d, %.3f after five updates of "
                 "1.2, and %.0f %% of that left after %.0f s\n", standard, first, up, 100 * left, P::kBackS);
}

// A window in a dark room stands past a gap as well, but stays: with something to see in it, it is drawn as it is from
// the first, though it is a fiftieth of the picture, and is the camera's white after kStaysS, kept once it is out of
// view. So it is with the signal unclean for half a field every second, and by glimpses, a second in every three. A sky
// that comes up behind the OSD, with no gap under it, is the camera's at once.
static void a_bright_window_is_the_cameras_white() {
  const auto room = [](double x, double row) { return 0.06 + 0.3 * (0.5 * row + 0.5 * x); };
  const auto window = [&](double x, double row) {
    return x > 0.3 && x < 0.5 && row > 0.2 && row < 0.32 ? 0.8 + 0.3 * (row - 0.2) / 0.12 : room(x, row);
  };
  LevelsBench b;
  b.show(1, window);
  const float at_once = b.pl.drawn().white, not_yet = b.pl.camera().white;
  double stayed_s = 1;
  for (; stayed_s < 10 && b.pl.camera().white < 0.75f; stayed_s += 0.1) b.show(0.1, window);
  b.show(1, window);
  b.show(2, room);
  const float stayed = b.pl.drawn().white;
  LevelsBench broken, g;
  int broken_s = 0, glimpses = 0;
  broken.show(1, room);
  for (; broken_s < 30 && broken.pl.camera().white < 0.9f; broken_s++) {
    broken.show(1, window);
    for (int k = 0; k < 120; k++) broken.line(false);
  }
  g.show(1, room);
  for (; glimpses < 30 && g.pl.camera().white < 0.9f; glimpses++) {
    g.show(1, window);
    g.show(2, room);
  }
  LevelsBench s;
  s.show(0.2, [](double x, double row) { return under_an_osd(x, row, 1.1); });
  s.show(0.2, [](double x, double row) { return row < 0.4 ? 0.7 + 0.4 * x : under_an_osd(x, row, 1.1); });
  const BlackWhite sky = s.pl.camera();
  const bool ok = at_once >= 0.9f && not_yet <= 0.7f && std::fabs(stayed_s - PassingWhite::kStaysS) < 0.25 &&
                  stayed >= 0.9f && broken_s >= 6 && broken_s <= 8 && glimpses >= 6 && glimpses <= 14 &&
                  sky.white >= 1.03f && sky.white <= 1.12f;
  CHECK(ok);
  if (shown(ok))
    std::fprintf(stderr, "  a window of 0.8 to 1.1: drawn %.3f at once (the camera's %.3f), the camera's after %.1f s, "
                 "%.3f once it has gone; after %d s of a signal that breaks every second, after %d glimpses; a sky of "
                 "0.7 to 1.1: %.3f\n", at_once, not_yet, stayed_s, stayed, broken_s, glimpses, sky.white);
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

// The lines that are black in the frame, whatever is on them, are not measured: a camera that has blanking there is
// not taken to be that dark. Both ways of drawing.
static void lines_that_are_not_seen_are_not_measured() {
  constexpr float kWhite = kNtscTv.white * (kBlank - kTip);
  constexpr int kSteps = 16;
  const Signal s = video(1.0, on_the_grid, [&](Signal &sg, int64_t line, double start) {
    // (which of its field's picture lines this is, counted from the field's first broad pulse as the decoder does)
    const int64_t field = 2 * line / kNtscTv.per_field, first = (field * kNtscTv.per_field + kNtscTv.eq) / 2;
    const int64_t k = line - first - kNtsc.window.first_line;
    const bool seen = kNtsc.window.lit(k);
    const double q = (kNtscTv.pic1 - kNtscTv.pic0) / kSteps;
    for (int i = 0; i < kSteps; i++)
      sg.put(start + (kNtscTv.pic0 + i * q) * kUs, start + (kNtscTv.pic0 + (i + 1) * q) * kUs,
             seen ? (0.2f + 0.7f * static_cast<float>(i) / (kSteps - 1)) * kWhite : kBlank);
  });
  for (const bool comb : {false, true}) {
    const BlackWhite got = watched(s, PictureOpts{.comb = comb, .auto_levels = true}).st.camera_range;
    const bool ok = near(got, {0.2f, 0.9f}, 0.03f);
    CHECK(ok);
    if (shown(ok))
      std::fprintf(stderr, "  comb %d: black %.3f white %.3f (sent: 0.2, 0.9)\n", comb, got.black, got.white);
  }
}

// Every case, in the order they are run in (cases.h; ctest has an entry for each: native/CMakeLists.txt).
static const TestCase kCases[] = {
    KP_CASE(the_picture_gets_its_own_black_and_white),
    KP_CASE(the_camera_range_only_widens),
    KP_CASE(a_weak_signal_keeps_the_range_but_teaches_nothing),
    KP_CASE(switched_off_and_on_again),
    KP_CASE(the_colour_does_not_move_the_points),
    KP_CASE(the_osd_is_not_the_cameras_white),
    KP_CASE(a_logo_goes_and_white_comes_back),
    KP_CASE(a_white_is_the_cameras_once_it_has_stayed),
    KP_CASE(a_bright_window_is_the_cameras_white),
    KP_CASE(white_is_where_the_standard_has_it),
    KP_CASE(highlights_over_the_standard_white_are_kept),
    KP_CASE(lines_that_are_not_seen_are_not_measured),
};

int main(int argc, char **argv) {
  run_cases(kCases, argc, argv);
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
