// kp_burst_lock_tests: the colour reference by itself (burst_lock.h), on bursts made here (ctest: "burst_lock.*"):
// how calm a moderately noisy signal's colour is drawn, how quiet, which way the bursts are taken, and the
// reference's drift: bounded through noise, kept through a fade, and found by a noisy signal; and that PAL's reference
// is not held half a turn off. (The decoder's colour in noise: weak_signal_tests.cpp.) Its checks and its noise are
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

// A moderately noisy signal's colour is still taken line by line, and drawn calm, the more the noisier its sync
// (BurstLock::calm): as it comes while the sync's snr is not known and at 50 and over, three tenths of each line's
// own down the field and 2 cells either side along it at 30 and under, half way there at 40. By the snr of the
// last ten judgements or so: one noisy one does not blur a clean signal's colour. NTSC only.
static void a_moderately_noisy_signal_has_calm_colour() {
  const auto at = [](std::initializer_list<float> snrs, bool pal = false) {
    BurstLock b(true);
    b.set_std(pal);
    for (const float snr : snrs) b.sync_snr(snr);
    return b.calm();
  };
  const Calm unknown = at({}), clean = at({57}), mid = at({40}), most = at({30}), under = at({20});
  CHECK(unknown.share == 0 && clean.share == 0);
  CHECK(std::fabs(mid.share - 0.65f) < 1e-3f && mid.cells == 1);
  CHECK(std::fabs(most.share - 0.3f) < 1e-3f && most.cells == 2);
  CHECK(under.share == most.share && under.cells == most.cells);
  CHECK(at({57, 30}).share == 0 && at({57, 30, 30, 30, 30}).share > 0.5f);
  CHECK(at({30}, true).share == 0);
}

// How quiet the colour is drawn (BurstLock::quiet, PictureOpts::quiet) goes by the colour path's noise over
// the bursts, not by the sync: as it comes until 32 bursts are in and with the noise under 0.055 of the bursts'
// size, whole from 0.067, three tenths of each row its own down the field then; half way at 0.061. And the noise
// itself goes with it, in MHz (bursts of 0.25 MHz, 0.08 of that: 0.02).
static void quiet_goes_by_the_colours_own_noise() {
  const auto at = [](float noise, int lines = 64) {  // (the colour path's noise, rms, of the bursts' size)
    BurstLock b(true);
    b.set_std(false);
    bool pal_v = false;
    for (int64_t li = 0; li < lines; li++) b.line(Burst{std::polar(0.25f, 0.f), noise * noise * 0.0625f}, li, 2.f, pal_v);
    return b.quiet();
  };
  CHECK(at(0.04f).along == 0 && at(0.04f).share == 1 && at(0.054f).along == 0);
  CHECK(at(0.08f, 20).along == 0);
  CHECK(std::fabs(at(0.061f).along - 0.5f) < 0.01f && std::fabs(at(0.061f).share - 0.65f) < 0.01f);
  CHECK(at(0.08f).along == 1 && std::fabs(at(0.08f).share - 0.3f) < 1e-3f && std::fabs(at(0.08f).noise - 0.02f) < 1e-4f);
}

// Line by line wants the bursts themselves clean too, not only the sync (BurstLock: behind the channel filter the
// sync's snr rises much more than the colour's). A sync clean enough for line by line, and bursts of 0.25 MHz: with
// a thirtieth of their power as the colour path's noise over them, line by line; as much noise as burst, averaged;
// 2.5 times the noise, line by line still, having begun so (it goes under 2). PAL keeps line by line: it averages
// nothing.
static void the_colour_goes_by_its_bursts_as_well() {
  const auto averaged = [](float noise, bool pal) {
    BurstLock b(true);
    b.set_std(pal);
    for (int k = 0; k < 20; k++) b.sync_snr(40);
    bool pal_v = false;
    for (int64_t li = 0; li < 200; li++) b.line(Burst{std::polar(0.25f, 0.f), noise}, li, 1.5f, pal_v);
    return b.averaging();
  };
  const bool clean = averaged(0.002f, false), snowy = averaged(0.0625f, false), between = averaged(0.025f, false),
             pal = averaged(0.0625f, true);
  const bool ok = !clean && snowy && !between && !pal;
  CHECK(ok);
  if (shown(ok))
    std::fprintf(stderr, "  bursts 31 times the noise: %s; as much as the noise: %s; 2.5 times: %s; PAL as much: %s\n",
                 clean ? "averaged" : "line by line", snowy ? "averaged" : "line by line",
                 between ? "averaged" : "line by line", pal ? "averaged" : "line by line");
}

// ---------------------------------------------------------------------------------------- the reference's drift

constexpr int64_t kSecond = 15734;  // NTSC lines
constexpr float kDepth = 1.5f;      // the sync depth the bursts are judged by, MHz

// What a stretch of lines is like: the sync's snr, the bursts' size (MHz), the noise on a burst's mean (each of I
// and Q, MHz) and the colour path's noise over it as the decoder measures it (a sample, mean square).
struct Lines {
  float sync_snr, burst;
  double sd;
  float noise;
};
constexpr Lines kClean{60, 0.25f, 0.003, 0.002f};  // taken line by line
constexpr Lines kNoisy{2, 0.25f, 0.25, 0.1f};      // a burst as large as its noise: averaged, and in colour
constexpr Lines kAtNoise{2, 0.025f, 0.25, 0.1f};   // a tenth of its noise: no colour to be had

// What a run of lines came to: how many of them it took for colour to be on (all of them: it never was); how many of
// its lines the last one without colour was, and the last whose V switch was read wrong (PAL; 0: none); and the
// reference's furthest from the subcarrier from its line `settled` on, rad.
struct Run {
  int64_t took = 0, grey_until = 0, v_wrong_until = 0;
  double furthest = 0;
};

// A BurstLock on the bursts of a subcarrier `dphi` rad a line off the nominal, with noise that is the same from run
// to run. hold: the decoder has every line's start, so that a noisy signal's bursts are averaged. pal: PAL's bursts,
// 45 degrees either side of the subcarrier by turns (every odd line's V switched).
struct Bursts {
  BurstLock lock;
  double dphi;
  Noise noise;
  bool pal;
  double jump = 0;  // the subcarrier's phase from here on, against where it was (rad: a camera switched off and on)
  int64_t line = 0;
  Bursts(double dphi_, uint64_t seed, bool hold = true, bool pal_ = false)
      : lock(hold), dphi(dphi_), noise{seed}, pal(pal_) {
    lock.set_std(pal);
  }
  // `count` more lines like `l`.
  Run run(int64_t count, const Lines &l, int64_t settled = 0) {
    Run r;
    r.took = count;
    bool pal_v = false;
    for (int64_t k = 0; k < count; k++, line++) {
      if (line % 16 == 0) lock.sync_snr(l.sync_snr);  // (about as often as the decoder judges the sync)
      const auto [nr, ni] = noise.normal2(l.sd);
      const cf b = std::polar(l.burst, static_cast<float>(std::remainder(at(line) + swing(line), 2 * M_PI)));
      lock.line(Burst{b + cf(static_cast<float>(nr), static_cast<float>(ni)), l.noise}, line, kDepth, pal_v);
      if (lock.on()) r.took = std::min(r.took, k);
      else r.grey_until = k + 1;
      if (pal && pal_v != v_switched(line)) r.v_wrong_until = k + 1;
      if (k >= settled) r.furthest = std::max(r.furthest, std::fabs(std::remainder(lock.phase() - at(line), 2 * M_PI)));
    }
    return r;
  }
  double at(int64_t li) const { return jump + dphi * static_cast<double>(li); }  // the subcarrier's phase on line li
  static bool v_switched(int64_t li) { return li % 2 == 1; }                     // PAL: line li's V switch
  double swing(int64_t li) const { return !pal ? 0 : v_switched(li) ? M_PI / 4 : -M_PI / 4; }  // its burst's
  // The reference against the subcarrier on the last line, rad.
  double off() const { return std::fabs(std::remainder(lock.phase() - at(line - 1), 2 * M_PI)); }
};

// Colour comes back at once after a long stretch of a signal at the noise (the reference's drift, burst_lock.h: an
// LG G7 stayed grey for 70 s at full strength after one, until a retune). A subcarrier 0.02 rad a line off the
// nominal (that G7's VTX): clean for half a second, 30 s of bursts a tenth the size of their noise with the sync
// noisy, then clean again. For each of sixteen runs of noise: colour before, none at the stretch's end, and back
// within a quarter of a second with the reference on the bursts.
static void back_after_noise(const char *what, bool hold) {
  int64_t slowest = 0;
  double worst = 0;
  bool ok = true;
  for (uint64_t seed = 1; seed <= 16; seed++) {
    Bursts s(0.02, 0x9e3779b97f4a7c15ull * seed, hold);
    s.run(kSecond / 2, kClean);
    const bool before = s.lock.on();
    s.run(30 * kSecond, kAtNoise);
    const bool grey = !s.lock.on();
    const int64_t took = s.run(kSecond / 2, kClean).took;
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
    std::fprintf(stderr, "  %s: colour back within %lld lines (the slowest of 16 runs), the reference at most %.3f "
                 "rad off\n", what, (long long)slowest, worst);
}

// With the hold the noise's bursts are averaged, and the drift is kept through a fade and bounded after it: the
// bound brings the colour back (without it, 3 of the 16 runs stay grey).
static void colour_comes_back_after_a_long_hold() { back_after_noise("30 s held through noise", true); }
// Without it they are followed line by line whatever the noise, and the noise makes a random walk of the drift: the
// bound alone keeps that where line by line pulls it back from (without the bound, 9 of the 16 runs stay grey).
static void and_without_the_hold() { back_after_noise("30 s of noise without the hold", false); }

// A fade keeps the drift (with the hold): a noisy signal in colour, its bursts averaged, 6000 lines at the noise,
// and the noisy signal again: back in colour within 400 lines in each of 32 runs of noise (130 on average; a drift
// that followed the noise through the fade took 500, and 3900 at the slowest).
static void a_fade_keeps_the_drift() {
  int64_t slowest = 0;
  bool ok = true;
  for (uint64_t seed = 1; seed <= 32; seed++) {
    Bursts s(0.02, 0x9e3779b97f4a7c15ull * seed);
    s.run(3 * kSecond, kNoisy);
    const bool before = s.lock.averaging() && s.lock.on();
    s.run(6000, kAtNoise);
    const int64_t took = s.run(kSecond, kNoisy).took;
    ok = ok && before && took < 400;
    slowest = std::max(slowest, took);
    if (!before) std::fprintf(stderr, "  run %llu: no colour before the fade\n", (unsigned long long)seed);
  }
  CHECK(ok);
  if (shown(ok))
    std::fprintf(stderr, "  after a fade of 6000 lines: colour back within %lld lines (the slowest of 32 runs)\n",
                 (long long)slowest);
}

// A noisy signal comes into colour, wherever its subcarrier is: bursts as large as their noise, averaged from the
// start, on the nominal subcarrier and 0.02 and 0.05 rad a line off it, the drift from 0: in colour within 5 s in
// each of 32 runs of noise. (A drift that only ever followed a mean that held the bursts left 2 or 3 of the 32
// without colour for good: noise had pushed it off, and kept there the mean never had the bursts back.)
static void a_noisy_signal_comes_into_colour() {
  for (const double dphi : {0.0, 0.02, 0.05}) {
    int64_t slowest = 0;
    for (uint64_t seed = 1; seed <= 32; seed++) {
      Bursts s(dphi, 0x9e3779b97f4a7c15ull * seed);
      slowest = std::max(slowest, s.run(5 * kSecond, kNoisy).took);
    }
    const bool ok = slowest < 5 * kSecond;
    CHECK(ok);
    if (shown(ok))
      std::fprintf(stderr, "  a noisy signal %.2f rad a line off: in colour within %lld lines (the slowest of 32 "
                   "runs)\n", dphi, (long long)slowest);
  }
}

// ---------------------------------------------------------------------------------------- PAL, half a turn off

constexpr int64_t kPalSecond = 15625;               // PAL lines
constexpr Lines kPalClean{60, 0.25f, 0, 0.002f};    // bursts without noise
constexpr Lines kPalShaky{60, 0.25f, 0.1, 0.002f};  // 0.4 rad of phase noise on each
constexpr int64_t kPalSettled = 1000;               // lines into a run: the reference is weighed from here on

// PAL's colour reference is not held half a turn off the subcarrier (burst_lock.h: it follows two lines' bursts at a
// time; in the whole decoder: weak_signal_tests.cpp). Clean PAL bursts of 0.25 MHz, 45 degrees either side of a
// subcarrier 0.02 rad a line off the nominal, by turns: half a second of them, then 1000 lines without any and the
// subcarrier's phase jumped by each 64th of a turn in turn (a camera switched off and on), then a second more. After
// every jump the picture is in colour with each line's V switch read right inside 30 lines (10 at the slowest), and
// stays so, the reference from kPalSettled lines on within 0.05 rad of the subcarrier. (Followed line by line, the 14
// jumps within 45 degrees of half a turn left it without colour for the whole second, the reference 2.97 rad off and
// every V switch read wrong.) And a reference that is right holds through noise: five seconds of bursts with a phase
// noise of 0.4 rad, in colour all the way, and never as much as a quarter turn off.
static void a_pal_reference_is_not_held_half_a_turn_off() {
  constexpr uint64_t kSeed = 0x9e3779b97f4a7c15ull;
  int64_t slowest = 0, stuck = 0;
  double worst = 0;
  for (int k = 0; k < 64; k++) {
    Bursts s(0.02, kSeed, true, true);
    const Run first = s.run(kPalSecond / 2, kPalClean);
    const bool before = s.lock.on() && first.v_wrong_until < 100;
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
  Bursts shaky(0.02, kSeed, true, true);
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
    KP_CASE(quiet_goes_by_the_colours_own_noise),
    KP_CASE(the_colour_goes_by_its_bursts_as_well),
    KP_CASE(colour_comes_back_after_a_long_hold),
    KP_CASE(and_without_the_hold),
    KP_CASE(a_fade_keeps_the_drift),
    KP_CASE(a_noisy_signal_comes_into_colour),
    KP_CASE(a_pal_reference_is_not_held_half_a_turn_off),
};

int main(int argc, char **argv) {
  run_cases(kCases, argc, argv);
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
