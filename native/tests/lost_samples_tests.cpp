// kp_lost_samples_tests: samples lost on the way to the decoder, which it is told of (FrontEnd::lost) (ctest:
// "lost_samples.*"). What the decoder shows of a signal made here with banks lost from it as a phone's USB lost
// them: its grid and its fields, a still and a moving picture's rows, the colours, and holes while it acquires.
// What it shares with the decoder's other test programs is in decoder_tests.h.
//
//   kp_lost_samples_tests              every case; exits 1 if any fails
//   kp_lost_samples_tests NAME...      those cases alone (--list: their names), as ctest runs them: an entry a case
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <utility>
#include <vector>

#include "cases.h"
#include "decoder_tests.h"
#include "log.h"
#include "video.h"

// The signal as the radio brings it with banks lost on the way, as a Galaxy S23+ lost them (an IQ capture of
// 2026-12-17: 7 % of its banks, in runs of one to four): a bank of 8192 samples at a time, and from bank `from` on
// (0.2 s: the fields' rhythm is known by then, which begins a field whose vertical sync is lost), of every 17 the
// 6th lost, of every 97 the 51st to the 54th. told: the decoder is told of each hole before the bank after it
// (FrontEnd::lost), as the app's watch tells it; else the stream is joined over it, as it was before. Its finished
// pictures (checked to come out in order down the picture, strips or not) and its counts.
constexpr size_t kBank = 8192, kLostFrom = 500;
static bool bank_lost(size_t bank, size_t from) {
  return bank >= from && (bank % 17 == 5 || (bank % 97 >= 50 && bank % 97 < 54));
}
static Watched banks_lost(const Signal &s, PictureOpts p, bool told, size_t from = kLostFrom) {
  Watched w;
  int next_y = 0;
  bool order_ok = true;
  FrontEnd fe(kFs, 0, [&](const Frame &f) {
    order_ok &= f.y0 == next_y && f.y1 > f.y0 && f.y1 <= f.height && (p.strips || f.finished());
    next_y = f.finished() ? 0 : f.y1;
    if (f.finished()) w.pics.push_back(Picture{std::vector<uint8_t>(f.data, f.data + size_t(f.width) * f.height * 4), {}});
  }, DecoderOpts{}, p);
  std::vector<float> block;
  uint64_t lost = 0;
  for (size_t bank = 0; bank * kBank < s.d.size(); bank++) {
    if (bank_lost(bank, from)) {
      lost += kBank;
      continue;
    }
    if (told) fe.lost(std::exchange(lost, 0));
    block.assign(s.d.begin() + bank * kBank, s.d.begin() + std::min(s.d.size(), (bank + 1) * kBank));
    fe.decode(block, kT0 + static_cast<double>(bank * kBank + block.size() - 1) / kFs);
  }
  w.st = fe.stats();
  CHECK(order_ok);
  return w;
}

// How far a lost bank's pictures may lie from the clean signal's: the lines after a hole are where the grid ran on to
// at its period, and the line PLL had them where the hsyncs it found put them, a few hundredths of a sample either
// way (where those were found is whole samples); these stripes go from black to white in four pixels, and that is up
// to 30 levels of a pixel. A line out of place, or one not drawn (black), is off by most of the range.
constexpr int kPllJitter = 40;
// The most a row of picture a differs from that row of b (frame lines, RGBX)
static int row_off(const Picture &a, const Picture &b, size_t y, size_t stride) {
  int most = 0;
  for (size_t x = y * stride; x < (y + 1) * stride; x++) most = std::max(most, std::abs(a.px[x] - b.px[x]));
  return most;
}

// Told of them, the decoder keeps its grid and its fields through the lost banks, whatever the picture switches:
// nothing re-phases, every field the clean signal has is there, and a still picture comes out as it does without
// them (the rows of the lines they cut into keep what the frame before had). Joined over them, the grid moves at
// nearly every hole.
static void lost_banks_keep_the_grid() {
  for (const Tv *tv : kBothTv)
    for (const PictureOpts p : {PictureOpts{}, PictureOpts{.comb = true}, PictureOpts{.strips = true},
                                PictureOpts{.comb = true, .smooth_lines = true, .hold_torn = true}}) {
      const Signal s = still_stripes(1.0, *tv);
      const Watched clean_w = watched(s, p), lost = banks_lost(s, p, true), joined = banks_lost(s, p, false);
      const bool same = same_pictures(clean_w.pics, lost.pics, 0, kPllJitter);
      const bool ok = lost.st.rephases == 0 && lost.st.acquisitions == 1 && lost.st.losses == 0 &&
                      lost.st.fields == clean_w.st.fields && lost.st.lines_lost > 0 && same && joined.st.rephases > 20;
      CHECK(ok);
      if (shown(ok))
        std::fprintf(stderr, "  %s, comb %d strips %d smooth %d hold %d: told: %llu re-phases, %llu fields (clean %llu), "
                     "%llu lines lost, pictures %s; joined: %llu re-phases\n",
                     tv->std.name, p.comb, p.strips, p.smooth_lines, p.hold_torn, (unsigned long long)lost.st.rephases,
                     (unsigned long long)lost.st.fields, (unsigned long long)clean_w.st.fields,
                     (unsigned long long)lost.st.lines_lost, same ? "the same" : "NOT the same",
                     (unsigned long long)joined.st.rephases);
    }
}

// A moving picture: each row of a picture is the clean signal's, or where the row's line was lost the one before it
// in the same field (two pictures back: the fields take turns), or the one before that if that was lost too, and so
// on (the run of four banks lost every 97 is nearly a PAL frame apart: it cuts the same rows a few frames running).
static void lost_rows_keep_the_picture_before() {
  for (const Tv *tv : kBothTv) {
    const Signal s = moving_stripes(1.0, *tv);
    const std::vector<Picture> clean_p = frames_of(s, PictureOpts{});
    const Watched lost = banks_lost(s, PictureOpts{}, true);
    bool ok = lost.pics.size() == clean_p.size() && lost.st.rephases == 0;
    size_t held = 0, rows = 0, wrong = 0;
    const size_t lines = static_cast<size_t>(tv->std.window.frame_lines());
    for (size_t i = 6; ok && i < lost.pics.size(); i++) {
      const size_t stride = clean_p[i].px.size() / lines;
      for (size_t y = 0; y < lines; y++) {
        rows++;
        if (row_off(lost.pics[i], clean_p[i], y, stride) <= kPllJitter) continue;
        held++;
        bool before = false;
        for (size_t back = 2; back <= std::min<size_t>(i, 20) && !before; back += 2)
          before = row_off(lost.pics[i], clean_p[i - back], y, stride) <= kPllJitter;
        wrong += !before;
      }
    }
    // (lines cut into: about a tenth after the losses begin, PAL a little more, the line after them held as well)
    ok &= wrong == 0 && held > rows / 40 && held < rows / 5;
    CHECK(ok);
    if (shown(ok))
      std::fprintf(stderr, "  %s, moving: %zu pictures (clean %zu), %llu re-phases, %zu of %zu rows held from a frame "
                   "before, %zu neither\n", tv->std.name, lost.pics.size(), clean_p.size(),
                   (unsigned long long)lost.st.rephases, held, rows, wrong);
  }
}

// Colour through lost banks: the colour bars, every row of the picture's middle (rows 100 to 380) at the colours sent,
// as they are without the holes (flat_colours_come_out_as_sent), with the comb filter and without. The colour's
// reference runs on over a hole as the grid does: the oscillator the bursts are measured against moves on by the
// samples lost (without it every hole was a step in the reference, and a dozen lines after it were drawn in the
// wrong hues: NTSC's bars 88 levels off. PAL's subcarrier makes nearly a whole number of cycles in a bank).
static void lost_banks_keep_the_colours() {
  for (const Tv *tv : kBothTv)
    for (const bool on : {true, false}) {
      const Watched w = banks_lost(bar_video(*tv, 1.0), on ? kComb : PictureOpts{}, true);
      double worst = 0;
      for (size_t i = w.pics.size() >= 6 ? w.pics.size() - 6 : 0; i < w.pics.size(); i++)
        for (int bar = 0; bar < 5; bar++)
          for (int y = 100; y < 380; y++) worst = std::max(worst, bar_drawn(w.pics[i], *tv, bar, y, y + 1).off);
      const bool ok = w.st.colour && w.st.rephases == 0 && w.st.losses == 0 && w.st.lines_lost > 0 && worst < 4;
      CHECK(ok);
      if (shown(ok))
        std::fprintf(stderr, "  %s, colour bars through lost banks, comb filter %s: colour %s, %llu lines lost, the "
                     "worst row %.1f off the colours sent\n", tv->std.name, on ? "on" : "off", w.st.colour ? "on" : "off",
                     (unsigned long long)w.st.lines_lost, worst);
    }
}

// Banks lost while the decoder is acquiring are joined over (there is no grid yet to keep): it acquires all the same,
// and keeps its grid through the holes after.
static void lost_banks_while_acquiring() {
  const Signal s = still_stripes(0.6);
  const Watched lost = banks_lost(s, PictureOpts{}, true, 0);
  const bool ok = lost.st.acquisitions == 1 && lost.st.losses == 0 && lost.st.rephases <= 1 && lost.st.lines_lost > 0 &&
                  same_pictures(frames_of(s, PictureOpts{}), lost.pics, 4, kPllJitter);
  CHECK(ok);
  if (shown(ok))
    std::fprintf(stderr, "  lost from the start: %llu acquisitions, %llu losses, %llu re-phases, %llu lines lost\n",
                 (unsigned long long)lost.st.acquisitions, (unsigned long long)lost.st.losses,
                 (unsigned long long)lost.st.rephases, (unsigned long long)lost.st.lines_lost);
}

// Every case, in the order they are run in (cases.h; ctest has an entry for each: native/CMakeLists.txt).
static const TestCase kCases[] = {
    KP_CASE(lost_banks_keep_the_grid),
    KP_CASE(lost_rows_keep_the_picture_before),
    KP_CASE(lost_banks_keep_the_colours),
    KP_CASE(lost_banks_while_acquiring),
};

int main(int argc, char **argv) {
  if (std::getenv("KP_TEST_DEBUG")) set_log_debug(true);
  run_cases(kCases, argc, argv);
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
