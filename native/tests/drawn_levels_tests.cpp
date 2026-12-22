// kp_drawn_levels_tests: the levels a noisy signal's lines are drawn against (drawn_levels.h; ctest: "drawn_levels.*"):
// by themselves on lines made here (a burst of noise moves nothing, blanking that slides is followed, the picture is
// not taken for a porch, a lock found in a fade does not keep the fade's depth, blanking is had afresh after a lost
// lock, they are given up once the sync levels agree), and through the decoder, a fade that takes the sync tip and
// leaves the picture: its brightness stays. Its checks are decoder_tests.h's.
//
//   kp_drawn_levels_tests              every case; exits 1 if any fails
//   kp_drawn_levels_tests NAME...      those cases alone (--list: their names), as ctest runs them: an entry a case
#include <cmath>
#include <cstdio>

#include "cases.h"
#include "decoder_tests.h"
#include "drawn_levels.h"
#include "rings.h"

// The sync's snr as the decoder has it: of a clean signal, of a noisy one, and right after a lock.
constexpr float kClean = 60, kNoisy = 12, kNotKnown = 0;

// Lines one after the other in a sync ring, each with its tip and its porch at levels of its own and noise on both.
struct LinesBench {
  SyncRing ring;
  DrawnLevels dl;
  Noise noise{0x9e3779b97f4a7c15ull};
  double ls = 1000;
  // A line with the signal's levels at `lv`, noise of sd MHz on the porch and tip_sd on the tip (which is then pulled
  // to 0, the middle of the band, as noise as large as that does). kept: what the sync levels say; snr: the sync's.
  void line(LevelPair lv, float sd, float tip_sd, LevelPair kept, float snr) {
    const int n = static_cast<int>(12 * kUs);
    std::vector<float> v(static_cast<size_t>(n));
    float held = 0;
    for (int i = 0; i < n; i++) {
      if (i % 10 == 0) held = static_cast<float>(noise.normal2(1).first);  // (1 MHz wide, as the sync path is)
      const bool tip = i < 4.7 * kUs;
      v[static_cast<size_t>(i)] = tip ? (tip_sd > 0.5f ? 0.f : lv.tip) + tip_sd * held : lv.blank + sd * held;
    }
    ring.put(static_cast<uint64_t>(std::llround(ls)), v.data(), v.size());
    const SyncSamples got{ring, static_cast<uint64_t>(std::llround(ls)) + v.size()};
    if (const auto sync = SyncReading::of(got, ls, kFs, kNtsc.fsc)) dl.line(*sync, 1, kept, false, snr);
    ls += std::round(kT);
  }
};

static bool at(LevelPair got, LevelPair want, float within) {
  return std::fabs(got.tip - want.tip) <= within && std::fabs(got.blank - want.blank) <= within;
}

// A quiet signal's levels are had within a few lines; a burst of noise, on the tip alone or on the line whole, moves
// them by next to nothing, however long the sync levels have gone elsewhere in it; and a level that slides, as a
// camera's blanking does down the field, is followed through a quiet signal and a noisy one.
static void a_burst_of_noise_moves_nothing() {
  constexpr LevelPair sent{kTip, kBlank}, lost{-0.6f, -0.1f};
  LinesBench b;
  for (int k = 0; k < 20; k++) b.line(sent, 0.02f, 0.02f, sent, kClean);
  const bool had = at(b.dl.levels(), sent, 0.03f) && !b.dl.in_use();
  for (int k = 0; k < 150; k++) b.line(sent, 0.05f, 1.5f, lost, kNoisy);
  const LevelPair tip_lost = b.dl.levels();
  for (int k = 0; k < 60; k++) b.line({0, 0.8f}, 1.5f, 1.5f, lost, kNoisy);  // (the porch pulled up with it)
  const LevelPair all_lost = b.dl.levels();
  const bool still = b.dl.in_use() && at(tip_lost, sent, 0.05f) && at(all_lost, sent, 0.2f);
  float worst[2] = {};
  for (const int noisy : {0, 1}) {
    LinesBench s;
    for (int k = 0; k < 240; k++) {
      const float by = -0.3f * static_cast<float>(k) / 240;
      s.line({kTip + by, kBlank + by}, noisy ? 0.15f : 0.02f, noisy ? 0.15f : 0.02f, sent, kNoisy);
      if (k >= 20) worst[noisy] = std::max(worst[noisy], std::fabs(s.dl.levels().blank - (kBlank + by)));
    }
  }
  const bool ok = had && still && worst[0] < 0.03f && worst[1] < 0.12f;
  CHECK(ok);
  if (shown(ok))
    std::fprintf(stderr, "  had %d; with the tip lost %.2f %.2f, with all of it lost %.2f %.2f (sent %.2f %.2f); a slide "
                 "followed to %.3f MHz quiet, %.3f noisy\n", had, tip_lost.tip, tip_lost.blank, all_lost.tip, all_lost.blank,
                 sent.tip, sent.blank, worst[0], worst[1]);
}

// The line grid some microseconds off in a noisy signal: what lies where the porch should be is picture, quiet and far
// above blanking, with no sync tip as deep as the transmitter's under it. It is not taken for blanking, for as long as
// it lasts. Blanking that has really moved that far has its tip under it, and is followed.
static void the_picture_is_not_taken_for_a_porch() {
  constexpr LevelPair sent{kTip, kBlank}, moved{kTip + 1, kBlank + 1};
  LinesBench b;
  for (int k = 0; k < 20; k++) b.line(sent, 0.02f, 0.02f, sent, kClean);
  for (int k = 0; k < 100; k++) b.line({kBlank, kGrey}, 0.02f, 0.02f, sent, kNoisy);
  const LevelPair slipped = b.dl.levels();
  for (int k = 0; k < 20; k++) b.line(moved, 0.02f, 0.02f, sent, kNoisy);
  const LevelPair after = b.dl.levels();
  const bool ok = at(slipped, sent, 0.05f) && at(after, moved, 0.05f);
  CHECK(ok);
  if (shown(ok))
    std::fprintf(stderr, "  through 100 lines of picture %.2f %.2f (sent %.2f %.2f), moved %.2f %.2f (to %.2f %.2f)\n",
                 slipped.tip, slipped.blank, sent.tip, sent.blank, after.tip, after.blank, moved.tip, moved.blank);
}

// A lock found in the middle of a fade: its first lines show the fade's shallow sync, and how noisy the signal is is
// not known yet. The transmitter's depth is had all the same once the lines show it, in a signal that stays noisy.
// (Taken for a clean signal's, the fade's depth was kept: three times the contrast.)
static void a_fade_at_the_lock_is_not_kept() {
  constexpr LevelPair sent{kTip, kBlank}, faded{0.25f * kTip, kBlank};
  LinesBench b;
  for (int k = 0; k < 20; k++) b.line(faded, 0.15f, 0.15f, faded, kNotKnown);
  const bool waits = !b.dl.in_use();  // (nor is it known to be noisy)
  for (int k = 0; k < 1000; k++) b.line(sent, 0.1f, 0.1f, sent, kNoisy);
  const LevelPair after = b.dl.levels();
  const bool ok = waits && b.dl.in_use() && at(after, sent, 0.1f);
  CHECK(ok);
  if (shown(ok))
    std::fprintf(stderr, "  not in use before the noise is known %d; a thousand lines on %.2f %.2f (sent %.2f %.2f)\n",
                 waits, after.tip, after.blank, sent.tip, sent.blank);
}

// The lock lost, and the signal back with its blanking elsewhere, noisy and its sync tip lost: blanking is the next
// line's at once, wherever the last ones had it, and the depth is still the transmitter's.
static void blanking_is_had_afresh_after_a_lost_lock() {
  constexpr LevelPair sent{kTip, kBlank}, moved{kTip + 1, kBlank + 1};
  LinesBench b;
  for (int k = 0; k < 20; k++) b.line(sent, 0.02f, 0.02f, sent, kClean);
  b.dl.restart();
  const bool given_up = !b.dl.in_use();
  b.line(moved, 0.05f, 1.5f, moved, kNoisy);
  const LevelPair first = b.dl.levels();
  for (int k = 0; k < 50; k++) b.line(moved, 0.05f, 1.5f, moved, kNoisy);
  const LevelPair after = b.dl.levels();
  const bool ok = given_up && at(first, moved, 0.15f) && at(after, moved, 0.1f);
  CHECK(ok);
  if (shown(ok))
    std::fprintf(stderr, "  given up with the lock %d; the first line after it %.2f %.2f, fifty on %.2f %.2f "
                 "(sent %.2f %.2f)\n",
                 given_up, first.tip, first.blank, after.tip, after.blank, moved.tip, moved.blank);
}

// The signal clean again, the sync levels still on their way back: these stay in use until those agree, and are not
// taken again by a clean signal, whatever its sync levels do (they jump with a flashing light: sync_levels.h).
static void they_are_given_up_once_the_sync_levels_agree() {
  constexpr LevelPair sent{kTip, kBlank};
  LinesBench b;
  for (int k = 0; k < 20; k++) b.line(sent, 0.02f, 0.02f, sent, kClean);
  b.line(sent, 0.02f, 1.5f, {-0.6f, -0.1f}, kNoisy);
  bool stays = b.dl.in_use();
  for (const float left : {0.7f, 0.4f, 0.1f}) {  // (how far the sync depth has still to go)
    b.line(sent, 0.02f, 0.02f, {kTip + left, kBlank}, kClean);
    stays &= b.dl.in_use();
  }
  b.line(sent, 0.02f, 0.02f, {kTip + 0.02f, kBlank}, kClean);
  const bool given = !b.dl.in_use();
  b.line(sent, 0.02f, 0.02f, {kTip + 1, kBlank + 1}, kClean);
  const bool not_again = !b.dl.in_use();
  CHECK(stays && given && not_again);
  if (shown(stays && given && not_again))
    std::fprintf(stderr, "  in use until they agree %d, given up then %d, not taken by a clean signal %d\n", stays, given,
                 not_again);
}

// Through the decoder: a grey picture whose sync tips are smeared by noise for a stretch of 150 lines twelve times a
// second, to a quarter of their depth on the mean (as a field recording's fades had them), blanking and the picture
// whole. Every row keeps its grey, in the stretch and behind it, with the comb filter and without. (Drawn against the
// sync levels, which the hold takes from the fold of the lines, thousands of rows were off it by more than a tenth of
// white, up to two thirds of white.) And a clean signal is drawn to the bit as without the hold.
static void a_lost_sync_tip_leaves_the_brightness() {
  Noise noise{0x2545f4914f6cdd1dull};
  const Signal plain = video(1.5, on_the_grid, nullptr);
  const Signal hit = video(1.5, on_the_grid, [&](Signal &s, int64_t line, double start) {
    if (line < 4000 || line % 1310 >= 150) return;
    float held = 0;
    const int64_t a = std::llround(start - 0.3 * kUs), n = std::llround(5.3 * kUs);
    for (int64_t i = 0; i < n; i++) {
      if (i % 10 == 0) held = static_cast<float>(noise.normal2(1).first);
      if (a + i < 0 || a + i >= static_cast<int64_t>(s.d.size())) continue;
      s.d[static_cast<size_t>(a + i)] = kBlank + 0.25f * (kTip - kBlank) + held;
    }
  });
  for (const bool comb : {false, true}) {
    const PictureOpts p{.comb = comb};
    const std::vector<Picture> want = frames_of(plain, p);
    const Watched got = watched(hit, p, nullptr, DecoderOpts{}, kLateCoasted);
    const auto mid = [](const Picture &f, int row) { return f.px[(static_cast<size_t>(row) * 720 + 360) * 4 + 1]; };
    const int grey = want.size() > 20 ? mid(want[20], 240) : 0;
    int off = 0, furthest = 0, rows = 0;
    for (size_t i = 4; i < got.pics.size(); i++)
      for (int row = 8; row < 472; row++, rows++) {
        const int by = std::abs(mid(got.pics[i], row) - grey);
        off += by > 25;
        furthest = std::max(furthest, by);
      }
    const bool ok = grey > 60 && got.pics.size() + 4 >= want.size() && got.st.holds >= 8 && got.st.rephases == 0 && off <= rows / 500;
    CHECK(ok);
    if (shown(ok))
      std::fprintf(stderr, "  comb %d: %zu pictures (clean: %zu), held %llu times, %llu re-phases, %d of %d rows off their grey (%d) by more "
                   "than 25, the furthest by %d\n", comb, got.pics.size(), want.size(), (unsigned long long)got.st.holds,
                   (unsigned long long)got.st.rephases, off, rows, grey, furthest);
    const bool same = same_pictures(want, frames_of(plain, p, nullptr, kNoHold), 40);
    CHECK(same);
    if (shown(same)) std::fprintf(stderr, "  comb %d: a clean signal as without the hold: %d\n", comb, same);
  }
}

// Every case, in the order they are run in (cases.h; ctest has an entry for each: native/CMakeLists.txt).
static const TestCase kCases[] = {
    KP_CASE(a_burst_of_noise_moves_nothing),
    KP_CASE(the_picture_is_not_taken_for_a_porch),
    KP_CASE(a_fade_at_the_lock_is_not_kept),
    KP_CASE(blanking_is_had_afresh_after_a_lost_lock),
    KP_CASE(they_are_given_up_once_the_sync_levels_agree),
    KP_CASE(a_lost_sync_tip_leaves_the_brightness),
};

int main(int argc, char **argv) {
  run_cases(kCases, argc, argv);
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
