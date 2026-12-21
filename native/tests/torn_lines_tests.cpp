// kp_torn_lines_tests: Hold torn lines (PictureOpts::hold_torn, torn_lines.h) (ctest: "torn_lines.*"). What the
// decoder shows of a signal made here with bursts of interference in it, of a clean one and of one with a dropout,
// by itself and with the app's other picture switches; and the rule on lines made here: a busy picture with a clean
// sync is not torn, and rows torn by the dozen are a weak signal's. (A signal upside down: weak_signal_tests.cpp.)
// What it shares with the decoder's other test programs is in decoder_tests.h.
//
//   kp_torn_lines_tests              every case; exits 1 if any fails
//   kp_torn_lines_tests NAME...      those cases alone (--list: their names), as ctest runs them: an entry a case
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <utility>
#include <vector>

#include "cases.h"
#include "decoder_tests.h"
#include "log.h"
#include "torn_lines.h"
#include "video.h"

// PictureOpts::hold_torn, by itself and with the app's other picture switches (the comb filter, smooth lines).
constexpr PictureOpts kHoldAlone{.hold_torn = true}, kAppPicture{.comb = true, .smooth_lines = true},
    kAppHolding{.comb = true, .smooth_lines = true, .hold_torn = true};

// Interference strong enough to capture the discriminator: its output anywhere in its range (+-10 MHz at 20 MS/s),
// a fresh value every sample.
static float interference(Noise &nz) { return static_cast<float>((nz.uniform() - 0.5) * 20); }
// ... in place of the signal over [t0, t1) seconds
static void interference(Signal &s, double t0, double t1, uint64_t seed) {
  Noise nz{seed};
  const size_t a = static_cast<size_t>(t0 * kFs), b = std::min(s.d.size(), static_cast<size_t>(t1 * kFs));
  for (size_t i = a; i < b; i++) s.d[i] = interference(nz);
}

// How many rows of got differ from the same rows of the clean decode's picture that began where it did (in over 2 %
// of their pixels, by more than 40 in a colour). A picture that began where none of the clean ones did: all of them.
static int rows_apart(const std::vector<Picture> &clean, const Picture &got) {
  const Picture *c = nullptr;
  for (const Picture &p : clean)
    if (std::fabs(p.times.t_first - got.times.t_first) < 0.3 * kT / kFs) c = &p;
  const size_t rowb = 720 * 4, rows = got.px.size() / rowb;
  if (!c || c->px.size() != got.px.size()) return static_cast<int>(rows);
  int n = 0;
  for (size_t r = 0; r < rows; r++) {
    int off = 0;
    for (size_t i = r * rowb; i < (r + 1) * rowb; i++) off += std::abs(c->px[i] - got.px[i]) > 40;
    n += off > static_cast<int>(rowb / 50);
  }
  return n;
}

// Bursts of interference 0.6 ms long (a Wi-Fi beacon's length, ~9 lines of a field), one every 102.4 ms (a beacon's
// period) on a still picture: in the picture each lands in, the rows it tears are left as they were a frame ago,
// so that picture is the clean one but for a row at the burst's edge. Without the switch they are torn.
// (Only the pictures the bursts land in are looked at: with or without the switch alike, the picture a frame after a
// burst has its top rows a little to one side, and with the comb filter the noise in the burst's place turns colour
// on for a few fields, which here is off.)
static void a_burst_shows_the_rows_before() {
  const Signal clean = still_stripes(0.9);
  Signal hit = clean;
  std::vector<double> at;  // when each burst begins (s)
  for (double t = 0.2; t + 0.0006 < 0.9; t += 0.1024) {
    interference(hit, t, t + 0.0006, 0x5eed0000u + at.size());
    at.push_back(t);
  }
  const int bursts = static_cast<int>(at.size());
  const DecoderOpts grey{.colour = false, .auto_levels = false};
  for (const auto &[base, holding] : {std::pair{PictureOpts{}, kHoldAlone}, std::pair{kAppPicture, kAppHolding}}) {
    const std::vector<Picture> ref = frames_of(clean, base, nullptr, grey);
    const Watched torn = watched(hit, base, nullptr, grey), held = watched(hit, holding, nullptr, grey);
    // the rows apart in the pictures the bursts land in
    const auto apart = [&](const std::vector<Picture> &got) {
      int n = 0;
      for (const Picture &p : got)
        for (const double t : at) n += p.times.t_first <= kT0 + t && kT0 + t < p.times.t_last ? rows_apart(ref, p) : 0;
      return n;
    };
    const int apart_torn = apart(torn.pics), apart_held = apart(held.pics);
    const bool ok = apart_torn >= 12 * bursts && apart_held <= 2 * bursts && held.st.rows_held > 0 &&
                    torn.pics.size() == held.pics.size();
    CHECK(ok);
    if (shown(ok))
      std::fprintf(stderr, "  %d bursts (comb %d, smooth %d): rows apart from the clean picture %d torn, %d held; rows "
                   "torn %llu, held %llu; pictures %zu / %zu\n", bursts, base.comb, base.smooth_lines, apart_torn,
                   apart_held, (unsigned long long)held.st.rows_torn, (unsigned long long)held.st.rows_held,
                   torn.pics.size(), held.pics.size());
  }
}

// A clean picture, moving, is never held: the same pictures with the switch as without it, to the byte.
static void a_clean_picture_is_never_held() {
  const Signal s = moving_stripes(0.5);
  for (const auto &[base, holding] : {std::pair{PictureOpts{}, kHoldAlone}, std::pair{kAppPicture, kAppHolding}}) {
    const Watched w = watched(s, holding);
    CHECK(same_pictures(frames_of(s, base), w.pics));
    CHECK(w.st.rows_torn == 0 && w.st.rows_held == 0);
  }
}

// A dropout of 0.2 s (interference in place of the signal): each row is held two frames in a row at most, so the
// first two frames of it (four pictures, a field each) are the picture before, and the rest is noise. Without the
// switch none is. Once the signal is back, so is the picture.
static void a_dropout_is_held_two_frames_at_most() {
  const Signal clean = still_stripes(0.9);
  Signal hit = clean;
  const double t0 = 0.4, t1 = 0.6;
  interference(hit, t0, t1, 0xd209);
  for (const auto &[base, holding] : {std::pair{PictureOpts{}, kHoldAlone}, std::pair{kAppPicture, kAppHolding}}) {
    const std::vector<Picture> ref = frames_of(clean, base);
    const auto like_clean = [&](const std::vector<Picture> &got, double from, double to) {
      int n = 0;
      for (const Picture &p : got)
        if (p.times.t_first > kT0 + from && p.times.t_last < kT0 + to)
          n += rows_apart(ref, p) * 20 < static_cast<int>(p.px.size() / (720 * 4));  // under 5 % of its rows
      return n;
    };
    const std::vector<Picture> torn = frames_of(hit, base), held = frames_of(hit, holding);
    const int in_torn = like_clean(torn, t0 + kT / kFs, t1), in_held = like_clean(held, t0 + kT / kFs, t1);
    const int after = like_clean(held, t1 + 2 * kLockS, 0.9), pictures_after = like_clean(ref, t1 + 2 * kLockS, 0.9);
    const bool ok = in_torn == 0 && in_held >= 2 && in_held <= 4 && after == pictures_after && after > 0;
    CHECK(ok);
    if (shown(ok))
      std::fprintf(stderr, "  a dropout (comb %d, smooth %d): pictures in it like the clean one %d torn, %d held; after "
                   "it %d of %d\n", base.comb, base.smooth_lines, in_torn, in_held, after, pictures_after);
  }
}

// ---------------------------------------------------------------------------------------- the rule by itself
// TornLines as the decoder drives it with the comb filter off, on lines made here at the test signal's levels: each
// kept a piece at a time, measured as it ends, and judged as its row is about to be drawn.
constexpr int kRows = kNtsc.window.lines;
struct Rule {
  TornLines torn{kFs};
  uint64_t at = 0;  // the next line's first sample
  Rule() { torn.set_std(kNtsc); }
  // A field (0 or 1) of the lines line(row): how many of its rows are held
  int field(int which, const std::function<std::vector<float>(int)> &line) {
    torn.begin_field();
    int held = 0;
    for (int k = 0; k < kRows; k++) {
      const std::vector<float> d = line(k);
      for (size_t i = 0; i < d.size(); i += 512) torn.keep(at + i, d.data() + i, std::min<size_t>(512, d.size() - i));
      torn.line(k, static_cast<double>(at), static_cast<double>(d.size()), +1.f, {kTip, kBlank});
      held += torn.hold_row(which, k, 0);
      at += d.size();
    }
    return held;
  }
};

// A line: its sync, and a picture at one level from end to end
static std::vector<float> a_line(float level) {
  std::vector<float> d(static_cast<size_t>(kT), kBlank);
  std::fill(d.begin(), d.begin() + std::lround(4.7 * kUs), kTip);
  std::fill(d.begin() + std::lround(kNtscTv.pic0 * kUs), d.begin() + std::lround(kNtscTv.pic1 * kUs), level);
  return d;
}
// ... with interference over [from, to) us of it
static std::vector<float> hit(std::vector<float> d, double from_us, double to_us, Noise &nz) {
  const size_t a = static_cast<size_t>(from_us * kUs), b = std::min(d.size(), static_cast<size_t>(to_us * kUs));
  for (size_t i = a; i < b; i++) d[i] = interference(nz);
  return d;
}

// A lamp shone into the camera: the picture far over white on every line, out of the video's reach from one end of
// it to the other. No line of it is torn, for its sync is clean. With interference over the sync as well, every
// line is.
static void a_busy_picture_with_a_clean_sync_is_not_torn() {
  const float lamp = 12;  // MHz: white is near 4, and nothing over 7 is the video's
  Rule clean, noisy;
  Noise nz{0x1a3b};
  int held = 0;
  for (int f = 0; f < 4; f++) held += clean.field(f % 2, [&](int) { return a_line(lamp); });
  CHECK(clean.torn.rows_torn() == 0 && held == 0);
  for (int f = 0; f < 4; f++) noisy.field(f % 2, [&](int) { return hit(a_line(lamp), 0, 9, nz); });
  CHECK(noisy.torn.rows_torn() == 4u * kRows);
}

// Rows torn by the dozen are a weak signal's, whose noise is shown as it is. Here every fourth line is torn, over
// its sync and half of its picture: the first of them are held, until enough of the last few hundred rows were
// torn, and from there on none is. A line that is noise from end to end is held all the same.
static void many_torn_rows_are_a_weak_signals() {
  Rule r;
  Noise nz{0x77ee};
  const auto clean = [](int) { return a_line(kGrey); };
  const auto weak = [&](int k) { return k % 4 == 0 ? hit(a_line(kGrey), 0, 35, nz) : a_line(kGrey); };
  const auto lost = [&](int k) { return k >= 101 && k <= 103 ? hit(a_line(kGrey), 0, 64, nz) : weak(k); };
  for (int f = 0; f < 2; f++) r.field(f, clean);  // (every row shown: a row is held only once it has been)
  const int first = r.field(0, weak);
  int later = r.field(1, weak);
  const uint64_t torn_before = r.torn.rows_torn();
  for (int f = 0; f < 4; f++) later += r.field(f % 2, weak);
  const uint64_t torn_later = r.torn.rows_torn() - torn_before;
  const int with_lost = r.field(0, lost);
  const bool ok = first > 0 && later == 0 && torn_later == 4u * ((kRows + 3) / 4) && with_lost == 3;
  CHECK(ok);
  if (shown(ok))
    std::fprintf(stderr, "  every fourth row torn: %d rows held in the first field of it, %d in the five after (%llu "
                 "torn in the last four); with three rows lost from end to end, %d held\n", first, later,
                 (unsigned long long)torn_later, with_lost);
}

// Every case, in the order they are run in (cases.h; ctest has an entry for each: native/CMakeLists.txt).
static const TestCase kCases[] = {
    KP_CASE(a_burst_shows_the_rows_before),
    KP_CASE(a_clean_picture_is_never_held),
    KP_CASE(a_dropout_is_held_two_frames_at_most),
    KP_CASE(a_busy_picture_with_a_clean_sync_is_not_torn),
    KP_CASE(many_torn_rows_are_a_weak_signals),
};

int main(int argc, char **argv) {
  if (std::getenv("KP_TEST_DEBUG")) set_log_debug(true);
  run_cases(kCases, argc, argv);
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
