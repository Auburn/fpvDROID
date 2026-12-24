// kp_burst_lock_tests: the colour reference by itself (burst_lock.h), on bursts made here (ctest: "burst_lock.*"):
// how calm a moderately noisy signal's colour is drawn, how far its noise is filtered, and what passes for a noisy
// one; that the reference comes through noise and fades, is found on a noisy signal, follows a subcarrier that jumps,
// told of it or not, and is not led off by one that sways; that PAL's lines with their V switched are told from the
// others; that a camera without colour stays grey; and that PAL's reference is not held half a turn off. (The
// decoder's colour in noise: weak_signal_tests.cpp, noise_filter_tests.cpp.) Its checks and its noise are
// decoder_tests.h's.
//
//   kp_burst_lock_tests              every case; exits 1 if any fails
//   kp_burst_lock_tests NAME...      those cases alone (--list: their names), as ctest runs them: an entry a case
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <initializer_list>

#include "burst_lock.h"
#include "cases.h"
#include "decoder_tests.h"

// A moderately noisy signal's colour is drawn calm, the more the noisier its sync
// (BurstLock::calm): as it comes while the sync's snr is not known and at 50 and over, three tenths of each line's
// own down the field and 2 cells either side along it at 30 and under, half way there at 40. By the snr of the
// last ten judgements or so: one noisy one does not blur a clean signal's colour.
static void a_moderately_noisy_signal_has_calm_colour() {
  const auto at = [](std::initializer_list<float> snrs) {
    BurstLock b;
    for (const float snr : snrs) b.sync_snr(snr);
    return b.calm();
  };
  const Calm unknown = at({}), clean = at({57}), mid = at({40}), most = at({30}), under = at({20});
  CHECK(unknown.share == 0 && clean.share == 0);
  CHECK(std::fabs(mid.share - 0.65f) < 1e-3f && mid.cells == 1);
  CHECK(std::fabs(most.share - 0.3f) < 1e-3f && most.cells == 2);
  CHECK(under.share == most.share && under.cells == most.cells);
  CHECK(at({57, 30}).share == 0 && at({57, 30, 30, 30, 30}).share > 0.5f);
}

// How noisy a line's colour is, and how far the noise filter goes (BurstLock::noise, PictureOpts::noise_filter), go by
// the colour path's noise over the bursts, not by the sync: not at all until 32 bursts are in and with the noise under
// 0.043 of the bursts' size, half way at 0.049, whole from 0.055. And the noise itself goes with it, mean square in MHz
// (bursts of 0.25 MHz, 0.08 of that: 0.02 squared).
static void the_noise_filter_goes_by_the_colours_own_noise() {
  const auto at = [](float noise, int lines = 64) {  // (the colour path's noise, rms, of the bursts' size)
    BurstLock b;
    for (int64_t li = 0; li < lines; li++) b.line(Burst{std::polar(0.25f, 0.f), noise * noise * 0.0625f}, li, 2.f);
    return b.noise();
  };
  CHECK(at(0.03f).filter == 0 && at(0.042f).filter == 0 && at(0.08f, 20).filter == 0);
  CHECK(std::fabs(at(0.049f).filter - 0.5f) < 0.01f);
  CHECK(at(0.08f).filter == 1 && std::fabs(at(0.08f).power - 0.0004f) < 1e-6f);
}

// A signal's colour is as noisy as its bursts too, not only as its sync (BurstLock: behind the channel filter the
// sync's snr rises much more than the colour's). A sync at an snr of 40, moderately noisy, and bursts of 0.25 MHz:
// with a thirtieth of their power as the colour path's noise over them, drawn as such a signal's; as much noise as
// burst, as a noisy one's; 2.5 times the noise, not yet, having begun clean (it goes under 2).
static void the_colour_goes_by_its_bursts_as_well() {
  const auto noisy = [](float noise) {
    BurstLock b;
    for (int k = 0; k < 20; k++) b.sync_snr(40);
    for (int64_t li = 0; li < 200; li++) b.line(Burst{std::polar(0.25f, 0.f), noise}, li, 1.5f);
    return b.calm().share > 0 && b.calm().share < 0.2f;
  };
  const bool clean = noisy(0.002f), snowy = noisy(0.0625f), between = noisy(0.025f);
  const bool ok = !clean && snowy && !between;
  CHECK(ok);
  if (shown(ok))
    std::fprintf(stderr, "  bursts 31 times the noise: %s; as much as the noise: %s; 2.5 times: %s\n",
                 clean ? "noisy" : "clean", snowy ? "noisy" : "clean", between ? "noisy" : "clean");
}

// ---------------------------------------------------------------------------------------- the reference in noise

constexpr int64_t kSecond = 15734;  // lines (NTSC's; PAL has 15625)
constexpr float kDepth = 1.5f;      // the sync depth the bursts are judged by, MHz

// What a stretch of lines is like: the sync's snr, the bursts' size (MHz), the noise on a burst's mean (each of I
// and Q, MHz) and the colour path's noise over it as the decoder measures it (a sample, mean square: measured on
// generated signals, five times the square of the noise on the mean).
struct Lines {
  float sync_snr, burst;
  double sd;
  float noise;
};
constexpr Lines kClean{60, 0.25f, 0.003, 0.002f};
constexpr Lines kNoisy{2, 0.25f, 0.25, 0.3125f};    // a burst as large as its noise: in colour
constexpr Lines kAtNoise{2, 0.025f, 0.25, 0.3125f};  // a tenth of its noise: no colour to be had

// What a run of lines came to: how many of them it took for colour to be on (all of them: it never was); how many of
// its lines the last one without colour was, and the last whose V switch was read wrong (PAL; 0: none); and the
// reference's furthest from the subcarrier from its line `settled` on, rad.
struct Run {
  int64_t took = 0, grey_until = 0, v_wrong_until = 0;
  double furthest = 0;
};

// A BurstLock on the bursts of a subcarrier `dphi` rad a line off the nominal, with noise that is the same from run
// to run. pal: PAL's bursts, 45 degrees either side of the subcarrier by turns (every odd line's V switched; turned:
// every even one's).
struct Bursts {
  BurstLock lock;
  LineColour colour;  // what it made of the last burst
  double dphi;
  Noise noise;
  bool pal;
  bool turned = false;
  double jump = 0;  // the subcarrier's phase from here on, against where it was (rad: a camera switched off and on)
  int64_t line = 0, last = 0;  // the next line; the last one that brought a burst
  Bursts(double dphi_, uint64_t seed, bool pal_ = false) : dphi(dphi_), noise{seed}, pal(pal_) {
    lock.set_std(pal);
  }
  // `count` more lines like `l`.
  Run run(int64_t count, const Lines &l, int64_t settled = 0) {
    Run r;
    r.took = count;
    for (int64_t k = 0; k < count; k++, line++) {
      if (line % 16 == 0) lock.sync_snr(l.sync_snr);  // (about as often as the decoder judges the sync)
      if (!pal && line % 262 >= 240) continue;        // (the lines between two fields' pictures bring none)
      last = line;
      const auto [nr, ni] = noise.normal2(l.sd);
      const cf b = std::polar(l.burst, static_cast<float>(std::remainder(at(line) + swing(line), 2 * M_PI)));
      colour = lock.line(Burst{b + cf(static_cast<float>(nr), static_cast<float>(ni)), l.noise}, line, kDepth);
      if (colour.on) r.took = std::min(r.took, k);
      else r.grey_until = k + 1;
      if (pal && colour.v_switched != v_switched(line)) r.v_wrong_until = k + 1;
      if (k >= settled) r.furthest = std::max(r.furthest, off());
    }
    return r;
  }
  // A second more of lines like `l`: how many of them until the reference is within 0.5 rad of the subcarrier for good.
  int64_t followed_after(const Lines &l) {
    int64_t after = 0;
    for (int64_t k = 0; k < kSecond; k++) {
      run(1, l);
      if (off() > 0.5) after = k + 1;
    }
    return after;
  }
  double at(int64_t li) const { return jump + dphi * static_cast<double>(li); }  // the subcarrier's phase on line li
  bool v_switched(int64_t li) const { return (li % 2 == 1) != turned; }          // PAL: line li's V switch
  double swing(int64_t li) const { return !pal ? 0 : v_switched(li) ? M_PI / 4 : -M_PI / 4; }  // its burst's
  // The reference against the subcarrier on that line, rad.
  double off() const { return std::fabs(std::remainder(colour.phase - at(last), 2 * M_PI)); }
};

constexpr uint64_t kSeeds = 0x9e3779b97f4a7c15ull;

// Colour comes back at once after a long stretch of a signal at the noise (an LG G7 stayed grey for 70 s at full
// strength after one, until a retune: the drift of a reference that followed the noise had walked off). A subcarrier
// 0.02 rad a line off the nominal (that G7's VTX): clean for half a second, 30 s of bursts a tenth the size of their
// noise with the sync noisy, then clean again. For each of sixteen runs of noise: colour before, none at the
// stretch's end, and back within a quarter of a second with the reference on the bursts.
static void back_after_noise(bool pal) {
  int64_t slowest = 0;
  double worst = 0;
  bool ok = true;
  for (uint64_t seed = 1; seed <= 16; seed++) {
    Bursts s(0.02, kSeeds * seed, pal);
    s.run(kSecond / 2, kClean);
    const bool before = s.colour.on;
    // (none, or so pale that nothing is to be seen of it)
    const float full = s.colour.size;
    s.run(30 * kSecond, kAtNoise);
    const bool grey = !s.colour.on || s.colour.size > 10 * full;
    const Run back = s.run(kSecond / 2, kClean);
    const int64_t took = std::max(back.took, back.v_wrong_until);
    const double e = s.off();
    const bool one = before && grey && took < kSecond / 4 && e < 0.2;
    ok = ok && one;
    slowest = std::max(slowest, took);
    worst = std::max(worst, e);
    if (!one)
      std::fprintf(stderr, "  run %llu: colour %s before the noise, %s at its end; after it %s (%lld lines), the "
                   "reference %.2f rad off\n", (unsigned long long)seed, before ? "on" : "off", grey ? "off" : "on",
                   took < kSecond / 2 ? "on" : "not back", (long long)took, e);
  }
  CHECK(ok);
  if (shown(ok))
    std::fprintf(stderr,
                 "  30 s through noise%s: colour back within %lld lines (the slowest of 16 runs), the reference "
                 "at most %.3f rad off\n",
                 pal ? ", PAL" : "", (long long)slowest, worst);
}
static void colour_comes_back_after_long_noise() {
  for (const bool pal : {false, true}) back_after_noise(pal);
}

// A fade is nothing to the reference: a noisy signal in colour, 6000 lines at the noise, and the noisy signal again: on
// the bursts within 400 lines in each of 32 runs of noise. Which of PAL's lines are switched is known before it, and
// again within 100 lines of its end.
static void a_fade_is_come_through(bool pal) {
  double worst = 0;
  bool ok = true;
  for (uint64_t seed = 1; seed <= 32; seed++) {
    Bursts s(0.02, kSeeds * seed, pal);
    s.run(kSecond, kNoisy);
    const Run first = s.run(2 * kSecond, kNoisy);
    const double before = first.furthest;
    s.run(6000, kAtNoise);
    const Run r = s.run(kSecond, kNoisy, 400);
    ok = ok && before < 0.6 && r.furthest < 0.6 && r.grey_until < 400 && first.v_wrong_until == 0 &&
         r.v_wrong_until < 100;
    worst = std::max({worst, before, r.furthest});
  }
  CHECK(ok);
  if (shown(ok))
    std::fprintf(stderr, "  a fade of 6000 lines%s: the reference at most %.2f rad off either side of it (32 runs)\n",
                 pal ? ", PAL" : "", worst);
}
static void a_fade_is_come_through() {
  for (const bool pal : {false, true}) a_fade_is_come_through(pal);
}

// A noisy signal comes into colour, wherever its subcarrier is: bursts as large as their noise from the start, on the
// nominal subcarrier and 0.02, 0.05 and 0.15 rad a line off it (375 Hz), the drift from 0: in colour and on the bursts
// within a second in each of 32 runs of noise, and from there on; and which of PAL's lines are switched is known within
// 80 lines (46), for good.
static void a_noisy_signal_comes_into_colour(bool pal) {
  for (const double dphi : {0.0, 0.02, 0.05, -0.15}) {
    double worst = 0;
    int64_t grey = 0, v_wrong = 0;
    for (uint64_t seed = 1; seed <= 32; seed++) {
      Bursts s(dphi, kSeeds * seed, pal);
      const Run r = s.run(5 * kSecond, kNoisy, kSecond);
      worst = std::max(worst, r.furthest);
      grey = std::max(grey, r.grey_until);
      v_wrong = std::max(v_wrong, r.v_wrong_until);
    }
    const bool ok = worst < 0.6 && grey < kSecond && v_wrong < 80;
    CHECK(ok);
    if (shown(ok))
      std::fprintf(stderr,
                   "  a noisy signal%s %.2f rad a line off: without colour until line %lld at most, a V switch read "
                   "wrong until line %lld, the reference from a second on at most %.2f rad off (32 runs)\n",
                   pal ? ", PAL" : "", dphi, (long long)grey, (long long)v_wrong, worst);
  }
}
static void a_noisy_signal_comes_into_colour() {
  for (const bool pal : {false, true}) a_noisy_signal_comes_into_colour(pal);
}

// ---------------------------------------------------------------------------------------- the subcarrier jumps

// The subcarrier is elsewhere from one line to the next (another camera, a camera switched on again, samples lost), by
// each 16th of a turn in turn. Lines until the reference is within 0.5 rad of it for good:
//  - a clean signal, whether the decoder has said so (moved()) or not;
//  - a noisy one that it has said so of, and one it has not: that the search finds.
static void a_subcarrier_that_jumps_is_followed(bool pal) {
  struct Case {
    const char *what;
    const Lines &like;
    bool told;
    int64_t within;
  };
  for (const Case &c : {Case{"clean, told", kClean, true, 40}, Case{"clean, not told", kClean, false, 80},
                        Case{"noisy, told", kNoisy, true, 600}, Case{"noisy, not told", kNoisy, false, 6000}}) {
    int64_t slowest = 0;
    for (int k = 1; k < 16; k++) {
      Bursts s(0.02, kSeeds * k, pal);
      s.run(kSecond, c.like);
      s.jump = 2 * M_PI * k / 16;
      if (c.told) s.lock.moved();
      slowest = std::max(slowest, s.followed_after(c.like));
    }
    CHECK(slowest < c.within);
    if (shown(slowest < c.within))
      std::fprintf(stderr, "  a jump of the subcarrier (%s%s): followed within %lld lines (the slowest of 15 jumps)\n",
                   pal ? "PAL, " : "", c.what, (long long)slowest);
  }
}
static void a_subcarrier_that_jumps_is_followed() {
  for (const bool pal : {false, true}) a_subcarrier_that_jumps_is_followed(pal);
}

// Another camera comes on, whose subcarrier is elsewhere and runs on otherwise as well, 25 to 125 Hz from the last
// one's.
//  - The decoder says so: the reference is on it at once, for a clean signal and a fair one, not a second later. (It is
//    as unsure of the drift then as at the start: 29 lines at the most. As sure of it as before, 96 and more.)
//  - Or does not know: the bursts say so (ColourReference::look_for_a_jump), of the drift as well: 117 lines at the
//    most for a clean signal, 235 for a fair one. (By the search alone, 781 and 1033.)
static void another_cameras_subcarrier_is_followed(bool pal) {
  constexpr Lines kFair{40, 0.25f, 0.05, 0.0125f};
  struct Case {
    const char *what;
    const Lines &like;
    bool told;
    int64_t within;
  };
  for (const Case &c : {Case{"clean, told", kClean, true, 60}, Case{"fair, told", kFair, true, 60},
                        Case{"clean, not told", kClean, false, 200}, Case{"fair, not told", kFair, false, 300}}) {
    int64_t slowest = 0;
    for (const double by : {0.01, -0.02, 0.03, -0.05})
      for (uint64_t seed = 1; seed <= 16; seed++) {
        Bursts s(0.03, kSeeds * seed, pal);
        s.run(2 * kSecond, c.like);
        s.jump = 2 * M_PI * static_cast<double>(seed) / 16 - by * static_cast<double>(s.line);  // (from here on another
                                                                                                // line)
        s.dphi += by;
        if (c.told) s.lock.moved();
        slowest = std::max(slowest, s.followed_after(c.like));
      }
    CHECK(slowest < c.within);
    if (shown(slowest < c.within))
      std::fprintf(stderr, "  another camera's subcarrier, 25 to 125 Hz from the last one's (%s%s): followed within "
                   "%lld lines (the slowest of 64)\n", pal ? "PAL, " : "", c.what, (long long)slowest);
  }
}
static void another_cameras_subcarrier_is_followed() {
  for (const bool pal : {false, true}) another_cameras_subcarrier_is_followed(pal);
}

// PAL: the lines whose V is switched are the others from one line to the next (another camera, or lines lost on the
// way). Every line read right from where to on, for good:
//  - a clean signal: at once where the decoder has said that it moved, else within eight lines or so;
//  - a noisy one: within 49 lines, and within 92.
static void the_switched_lines_are_the_others_now() {
  struct Case {
    const char *what;
    const Lines &like;
    bool told;
    int64_t within;
  };
  for (const Case &c : {Case{"clean, told", kClean, true, 3}, Case{"clean, not told", kClean, false, 12},
                        Case{"noisy, told", kNoisy, true, 100}, Case{"noisy, not told", kNoisy, false, 200}}) {
    int64_t slowest = 0;
    bool in_colour = true;
    for (uint64_t seed = 1; seed <= 32; seed++) {
      Bursts s(0.02, kSeeds * seed, true);
      const Run before = s.run(kSecond, c.like);
      s.turned = true;
      if (c.told) s.lock.moved();
      slowest = std::max(slowest, s.run(kSecond, c.like).v_wrong_until);
      in_colour = in_colour && before.v_wrong_until < 200 && s.colour.on && s.off() < 0.6;
    }
    const bool ok = slowest < c.within && in_colour;
    CHECK(ok);
    if (shown(ok))
      std::fprintf(stderr, "  PAL, the other lines are the switched ones now (%s): read right within %lld lines (the "
                   "slowest of 32)%s\n", c.what, (long long)slowest, in_colour ? "" : ", and NOT IN COLOUR");
  }
}

// Reflections turn a clean signal's bursts for some tens of lines and let them go again, by as much as a radian and a
// half: that is no jump. The reference is back within 0.3 rad 100 lines after each of twenty such spells, and never
// takes the picture's colour half a turn round.
static void bursts_turned_for_a_while_are_no_jump() {
  Bursts s(0.02, kSeeds);
  s.run(kSecond, kClean);
  double after = 0, most = 0;
  for (int spell = 0; spell < 20; spell++) {
    for (int li = 0; li < 40; li++) {
      s.jump = (spell % 2 ? 1.5 : -1.5) * std::sin(M_PI * li / 40);
      s.run(1, kClean);
      most = std::max(most, std::fabs(std::remainder(s.colour.phase - 0.02 * static_cast<double>(s.last), 2 * M_PI)));
    }
    s.jump = 0;
    s.run(100, kClean);
    after = std::max(after, s.off());
    s.run(200, kClean);
  }
  CHECK(after < 0.3 && most < 1.5);
  if (shown(after < 0.3 && most < 1.5))
    std::fprintf(stderr,
                 "  bursts turned by 1.5 rad for 40 lines at a time: the reference up to %.2f rad with them, %.2f "
                 "100 lines later\n",
                 most, after);
}

// A clean signal's bursts sway in a flight, by reflections: here 0.4 rad (rms), and for some 100 lines at a time, for
// 8 times 10 s. The subcarrier runs on as ever, and the colour is drawn with 0.8 of the sway, as it always is, to
// within 0.6 rad. (With the sway not counted as noise in the search, that took it for a subcarrier that ran on
// otherwise, and the colour was up to 1.55 rad off.)
static void a_swaying_signal_keeps_its_colours() {
  constexpr double kSway = 0.4, kLasts = 100;
  double most = 0;
  for (uint64_t seed = 1; seed <= 8; seed++) {
    Bursts s(0.02, kSeeds * seed);
    Noise walk{kSeeds * (seed + 100)};
    s.run(kSecond / 2, kClean);
    const double kept = std::exp(-1 / kLasts), step = kSway * std::sqrt(1 - kept * kept);
    for (int64_t k = 0; k < 10 * kSecond; k++) {
      s.jump = kept * s.jump + walk.normal2(step).first;
      s.run(1, kClean);
      if (s.last != s.line - 1) continue;
      most = std::max(most, std::fabs(std::remainder(s.colour.phase - s.at(s.last) + 0.2 * s.jump, 2 * M_PI)));
    }
  }
  CHECK(most < 0.6);
  if (shown(most < 0.6))
    std::fprintf(stderr, "  bursts swaying by %.1f rad for 80 s: drawn at most %.2f rad off\n", kSway, most);
}

// ---------------------------------------------------------------------------------------- a camera without colour

// How strong the picture's colour is drawn, of what it is with a clean signal's bursts of 0.25 MHz.
static double strength(const LineColour &c) { return c.on ? 0.25 / c.size : 0; }

// A camera that sends no burst: grey, however noisy it gets (the noise in its place is no colour), from the start and
// after one with colour. And but for one line in 200 with a tone of something else's there, as large as half a burst and as
// quiet, that lies another way on every line (an OSD chip without a camera, recorded; with only the noise within a burst
// taken for noise, one line in 5 was coloured, up to twice as strongly as colours are). And a noisy signal that has a
// burst, as large as its noise, keeps most of its colour.
static void a_camera_without_colour_stays_grey(bool pal) {
  const auto most = [](Bursts &s, const Lines &l, int64_t lines) {
    double m = 0;
    for (int64_t k = 0; k < lines; k++) {
      s.run(1, l);
      m = std::max(m, strength(s.colour));
    }
    return m;
  };
  // how many of so many lines are drawn more than a tenth as strong
  const auto share = [](Bursts &s, const Lines &l, int64_t lines) {
    int64_t n = 0;
    for (int64_t k = 0; k < lines; k++) s.run(1, l), n += strength(s.colour) > 0.1;
    return static_cast<double>(n) / static_cast<double>(lines);
  };
  double from_start = 0, after = 0, tone = 0, tone_after = 0, coloured = 1;
  for (uint64_t seed = 1; seed <= 8; seed++) {
    for (const Lines &l : {Lines{60, 0, 0.003, 4.5e-5f}, Lines{20, 0, 0.08, 0.032f}, Lines{2, 0, 0.25, 0.3125f}}) {
      Bursts s(0.02, kSeeds * seed, pal);
      from_start = std::max(from_start, most(s, l, 2 * kSecond));
      Bursts t(0.02, kSeeds * seed, pal);
      t.run(kSecond, kClean);
      t.run(kSecond / 4, l);
      after = std::max(after, most(t, l, 2 * kSecond));
    }
    const Lines other{60, 0, 0.1, 0.005f};
    Bursts u(0.02, kSeeds * seed, pal);
    tone += share(u, other, 8 * kSecond) / 8;
    Bursts v(0.02, kSeeds * seed, pal);
    v.run(kSecond, kClean);
    v.run(kSecond / 4, other);
    tone_after += share(v, other, 8 * kSecond) / 8;
    Bursts s(0.02, kSeeds * seed, pal);
    s.run(kSecond, kNoisy);
    for (int64_t k = 0; k < kSecond; k++) s.run(1, kNoisy), coloured = std::min(coloured, strength(s.colour));
  }
  const bool ok = from_start < 0.25 && after < 0.25 && tone < 0.005 && tone_after < 0.005 && coloured > 0.6;
  CHECK(ok);
  if (shown(ok))
    std::fprintf(stderr, "  no burst%s: colour at most %.2f as strong as it would be, %.2f after a camera with colour; "
                 "with a tone in its place on %.4f, %.4f of the lines; a burst as large as its noise: %.2f and over\n",
                 pal ? ", PAL" : "", from_start, after, tone, tone_after, coloured);
}
static void a_camera_without_colour_stays_grey() {
  for (const bool pal : {false, true}) a_camera_without_colour_stays_grey(pal);
}

// ---------------------------------------------------------------------------------------- PAL, half a turn off

constexpr int64_t kPalSecond = 15625;               // PAL lines
constexpr Lines kPalClean{60, 0.25f, 0, 0.002f};    // bursts without noise
constexpr Lines kPalShaky{60, 0.25f, 0.1, 0.002f};  // 0.4 rad of phase noise on each
constexpr int64_t kPalSettled = 1000;               // lines into a run: the reference is weighed from here on

// PAL's colour reference is not held half a turn off the subcarrier (in the whole decoder: weak_signal_tests.cpp),
// however the subcarrier jumps, and the decoder not knowing of it. Clean PAL bursts of 0.25 MHz, 45 degrees either side
// of a subcarrier 0.02 rad a line off the nominal, by turns: half a second of them, then 1000 lines without any and the
// subcarrier's phase jumped by each 64th of a turn in turn (a camera switched off and on), then a second more. After
// every jump the picture is in colour with each line's V switch read right inside 30 lines (from the first one on), and
// stays so, the reference from kPalSettled lines on within 0.05 rad of the subcarrier. (A reference that read a line's
// V switch from the side of it the line's burst lies on, and followed the bursts so, was held half a turn off by the 14
// jumps within 45 degrees of that: no colour for the whole second, every V switch read wrong.) And a reference that is
// right holds through noise: five seconds of bursts with a phase noise of 0.4 rad, in colour all the way, and never as
// much as a quarter turn off.
static void a_pal_reference_is_not_held_half_a_turn_off() {
  constexpr uint64_t kSeed = kSeeds;
  int64_t slowest = 0, stuck = 0;
  double worst = 0;
  for (int k = 0; k < 64; k++) {
    Bursts s(0.02, kSeed, true);
    const Run first = s.run(kPalSecond / 2, kPalClean);
    const bool before = s.colour.on && first.v_wrong_until < 100;
    s.line += 1000;
    s.jump = 2 * M_PI * k / 64;
    const Run r = s.run(kPalSecond, kPalClean, kPalSettled);
    const int64_t took = std::max(r.grey_until, r.v_wrong_until);
    const bool one = before && took < 30 && r.furthest < 0.05;
    CHECK(one);
    stuck += took == kPalSecond;
    slowest = std::max(slowest, took);
    worst = std::max(worst, r.furthest);
    if (!one)
      std::fprintf(stderr, "  a jump of %d/64 of a turn: without colour for %lld lines, the V switch wrong for %lld, "
                   "of %lld; the reference up to %.2f rad off\n", k, (long long)r.grey_until,
                   (long long)r.v_wrong_until, (long long)kPalSecond, r.furthest);
  }
  if (shown(stuck == 0 && slowest < 30))
    std::fprintf(stderr, "  PAL, 64 jumps of the subcarrier: %lld left without colour or with the V switch wrong for "
                 "the whole second; right again within %lld lines, the reference then at most %.3f rad off\n",
                 (long long)stuck, (long long)slowest, worst);
  Bursts shaky(0.02, kSeed, true);
  shaky.run(kPalSecond / 2, kPalClean);
  const Run r = shaky.run(5 * kPalSecond, kPalShaky, kPalSettled);
  const bool steady = r.grey_until == 0 && r.furthest < M_PI / 2;
  CHECK(steady);
  if (shown(steady))
    std::fprintf(stderr, "  PAL, bursts with 0.4 rad of phase noise for 5 s: without colour for %lld lines, the "
                 "reference at most %.2f rad off\n", (long long)r.grey_until, r.furthest);
}

// Every case, in the order they are run in (cases.h; ctest has an entry for each: native/CMakeLists.txt).
static const TestCase kCases[] = {
    KP_CASE(a_moderately_noisy_signal_has_calm_colour),
    KP_CASE(the_noise_filter_goes_by_the_colours_own_noise),
    KP_CASE(the_colour_goes_by_its_bursts_as_well),
    KP_CASE(colour_comes_back_after_long_noise),
    KP_CASE(a_fade_is_come_through),
    KP_CASE(a_noisy_signal_comes_into_colour),
    KP_CASE(a_subcarrier_that_jumps_is_followed),
    KP_CASE(another_cameras_subcarrier_is_followed),
    KP_CASE(the_switched_lines_are_the_others_now),
    KP_CASE(bursts_turned_for_a_while_are_no_jump),
    KP_CASE(a_swaying_signal_keeps_its_colours),
    KP_CASE(a_camera_without_colour_stays_grey),
    KP_CASE(a_pal_reference_is_not_held_half_a_turn_off),
};

int main(int argc, char **argv) {
  run_cases(kCases, argc, argv);
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
