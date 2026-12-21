// kp_decoder_tests: the decoder's sync tracking on a signal made here (ctest: "decoder"): the lock, strips, the
// picture window, levels that jump or slide, the vertical flywheel, the comb filter's picture, and the picture's own
// black and white points. A weak
// signal has a program of its own (weak_signal_tests.cpp), and so have torn lines and samples lost on the way
// (torn_lines_tests.cpp, lost_samples_tests.cpp); what they share is in decoder_tests.h.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "biquad.h"
#include "decoder_tests.h"
#include "deinterlace.h"
#include "field_rhythm.h"
#include "log.h"
#include "picture_filters.h"
#include "picture_levels.h"
#include "rings.h"
#include "sync_levels.h"
#include "video.h"

// ---------------------------------------------------------------------------------------- the checks

static void locks_on_a_clean_signal() {
  const DecoderStats &st = clean();
  CHECK(!st.acquiring && st.acquisitions == 1 && st.losses == 0);
  CHECK(st.rephases == 0);
  CHECK(st.lock_recent > 0.95f);
  CHECK(std::fabs(st.line_us - 63.5556) < 0.01);
  CHECK(std::fabs(st.tip - kTip) < 0.1f && std::fabs(st.blank - kBlank) < 0.1f);
}

// A dip that runs into the hsync from the front (the black edge of an OSD character at the end of a line, a
// click): the pulse begins 0.85 us early and is that much longer. The grid stays where it is: no line is lost,
// and nothing re-phases.
static void a_dip_ahead_of_the_hsync() {
  const DecoderStats st = decode(video(0.4, on_the_grid, [](Signal &s, int64_t line, double start) {
    if (line % 97 == 40) s.put(start - 0.85 * kUs, start, kTip - 1.f);
  }));
  CHECK(st.rephases == 0);
  CHECK(st.acquisitions == 1 && st.losses == 0);
  CHECK(st.lines_locked == clean().lines_locked);
}

// One that splits the hsync: 1.3 us of it, a gap, and the rest, which alone is long enough to be an hsync and
// begins 1.6 us late.
static void a_gap_in_the_hsync() {
  const DecoderStats st = decode(video(0.4, on_the_grid, [](Signal &s, int64_t line, double start) {
    if (line % 97 == 40) s.put(start + 1.3 * kUs, start + 1.6 * kUs, kBlank + 1.f);
  }));
  CHECK(st.rephases == 0);
  CHECK(st.lines_locked == clean().lines_locked);
}

// The transmitter's line timing steps: every line from one on comes later. Inside the window (5.1 us either
// side of where the hsync is due) the line PLL follows without losing a line; past it the grid re-phases, once.
static void a_step_in_the_line_timing() {
  for (const double us : {0.5, 1.5, 4.0, -0.5, -4.0}) {
    const DecoderStats st = decode(video(0.4, [us](int64_t line) { return line >= 3000 ? us * kUs : 0.0; }, nullptr));
    CHECK(st.rephases == 0);
    CHECK(st.lines_locked == clean().lines_locked);
    if (st.rephases || st.lines_locked != clean().lines_locked)
      std::fprintf(stderr, "  step %+.1f us: %llu re-phases, %llu lines locked (clean: %llu)\n", us,
                   (unsigned long long)st.rephases, (unsigned long long)st.lines_locked,
                   (unsigned long long)clean().lines_locked);
  }
  const DecoderStats st = decode(video(0.4, [](int64_t line) { return line >= 3000 ? 12.0 * kUs : 0.0; }, nullptr));
  CHECK(st.rephases == 1);
  CHECK(st.acquisitions == 1 && st.losses == 0);
}

// ---------------------------------------------------------------------------------------- strips

// With strips on, the pictures are the same as without them, lines and times, and every field goes out in strips
// that add up to it: whatever smooth lines and the comb filter (which draws each line a line late, a PAL line two
// lines late) do.
static void strips_add_up_to_the_frames() {
  // (each signal ends in the middle of a field: in strips a field is done with its last line, whole when the next
  // one begins, so at a field's end the strips would be a picture ahead)
  for (const auto &[tv, seconds] : {std::pair{&kNtscTv, 0.3}, std::pair{&kPalTv, 0.31}}) {
    const Signal s = moving_stripes(seconds, *tv);
    // a field's lines, kStripRows to a strip (a strip may wait a line for smooth lines): 8 for NTSC's 242, 9 for
    // PAL's 288
    const int strips = (tv->std.window.lines + kStripRows - 1) / kStripRows;
    for (int combo = 0; combo < 4; combo++) {
      PictureOpts p;
      p.smooth_lines = combo & 1;
      p.comb = combo & 2;
      const std::vector<Picture> plain = frames_of(s, p);
      p.strips = true;
      int per_frame = 0;
      const std::vector<Picture> in_strips = frames_of(s, p, &per_frame);
      CHECK(plain.size() >= tv->fields(seconds - kLockS) && plain.size() == in_strips.size());
      bool same = plain.size() == in_strips.size(), same_times = same;
      for (size_t i = 0; same && i < plain.size(); i++) {
        same = plain[i].px == in_strips[i].px;
        const LineTimes &a = plain[i].times, &b = in_strips[i].times;
        same_times &= a.t_first == b.t_first && a.t_last == b.t_last;
      }
      CHECK(same);
      CHECK(same_times);
      const bool count_ok = per_frame >= strips - 1 && per_frame <= strips + 1;
      CHECK(count_ok);
      if (shown(same && count_ok))
        std::fprintf(stderr, "  %s, smooth %d comb %d: %zu / %zu frames, %d strips a frame\n", tv->std.name,
                     p.smooth_lines, p.comb, plain.size(), in_strips.size(), per_frame);
    }
  }
}

// A keeper (the DVR) takes every finished picture's storage, after the sink has had the frame, and gives a spare for
// the next. The preview the sink builds from the strips, with their lower lines from the picture kept (Frame::rest),
// is after every strip the picture as it stands, and each finished one the plain decoder's.
static void kept_pictures_leave_the_strips_whole() {
  for (const auto *tv : {&kNtscTv, &kPalTv}) {
    const Signal signal = moving_stripes(0.3, *tv);
    PictureOpts p;
    p.strips = p.smooth_lines = true;
    const auto expected = frames_of(signal, p);
    size_t count = 0;
    bool correct = true;
    std::vector<uint8_t> preview, snapshot;
    PictureBuffer spare;
    const uint8_t *finished = nullptr;  // the picture the sink was last given whole
    FrontEnd fe(kFs, 0, [&](const Frame &f) {
      const size_t bytes = size_t(f.width) * f.height * 4;
      preview.resize(bytes);
      snapshot.resize(bytes);
      f.copy_rows(preview.data(), f.y0, f.y1);
      f.copy_rows(snapshot.data(), 0, f.height);
      correct &= preview == snapshot;
      if (!f.finished()) return;
      correct &= count < expected.size() && preview == expected[count].px;
      ++count;
      finished = f.data;
    }, {}, p, [&](const Frame &f, PictureBuffer &picture) {
      correct &= f.finished() && f.data == finished && picture->data() == finished;
      if (!spare) spare = std::make_shared<std::vector<uint8_t>>(picture->size(), 0xa5);
      picture.swap(spare);
    });
    feed(fe, signal, [](size_t) {});
    CHECK(count == expected.size() && count > 1 && correct);
  }
}

// A frame's times: its first line was taken about a field (262.5 lines) before its last, and after the frame
// before's last. A decoder that is not told when its samples were taken says nothing.
static void frames_say_when_their_lines_were_taken() {
  const Signal s = moving_stripes(0.3);
  const std::vector<Picture> f = frames_of(s, PictureOpts{});
  CHECK(f.size() >= 8);
  for (size_t i = 2; i < f.size(); i++) {
    const double lines = (f[i].times.t_last - f[i].times.t_first) * kFs / kT;
    CHECK(lines > 235 && lines < 245);  // first row to last row: 241 lines apart
    if (i > 2) CHECK(f[i].times.t_first > f[i - 1].times.t_last);
  }
  int frames = 0, timed = 0;
  FrontEnd fe(kFs, 0, [&](const Frame &fr) {
    frames++;
    timed += fr.times.t_first != 0 || fr.times.t_last != 0;
  });
  fe.decode(s.d, {});
  CHECK(frames >= 8 && timed == 0);
}

// ---------------------------------------------------------------------------------------- the picture window

// A camera sends more than the standard's active picture. On a lit NTSC recording its picture ran 8.85-62.3 us after
// the hsync, on lines 19-258 or 20-259 (by field) after the line of the field's first broad pulse (video_std.h).
// All of that is in the frame, with blanking either side: each field's 240 lines, and each line its whole width.
static void the_window_keeps_the_whole_picture() {
  constexpr float kWhite = 4.f;  // 0.8 of black to white
  constexpr int kLit = 140, kDark = 40;
  const Signal s = video(0.3, on_the_grid, [](Signal &s, int64_t line, double start) {
    s.put(start + 9.4 * kUs, start + 62.0 * kUs, kBlank);
    // the line's number after the line of its field's first broad pulse (the field's half line 6)
    const int64_t field = 2 * line / kHalfLinesPerField, broad = (field * kHalfLinesPerField + 6) / 2;
    const int64_t top = field % 2 ? 20 : 19, n = line - broad;
    if (n >= top && n < top + 240) s.put(start + 8.85 * kUs, start + 62.3 * kUs, kWhite);
  });
  const std::vector<Picture> f = frames_of(s, PictureOpts{});
  CHECK(f.size() >= 12);
  // a field's row (each is two lines of the frame) at x: its red
  const auto px = [](const Picture &p, int row, int x) { return p.px[(static_cast<size_t>(2 * row) * 720 + x) * 4]; };
  int tops[2] = {}, left = 720, right = -1;
  bool ok = f.size() >= 12;
  for (size_t i = 4; i < f.size(); i++) {
    int first = -1, last = -1, lit = 0;
    for (int r = 0; r < kNtsc.window.lines; r++) {
      if (px(f[i], r, 360) <= kLit) continue;
      lit++;
      if (first < 0) first = r;
      last = r;
      // across: one lit run, with dark columns at both ends
      int x0 = 0, x1 = 719;
      while (x0 < 720 && px(f[i], r, x0) <= kLit) x0++;
      while (x1 > x0 && px(f[i], r, x1) <= kLit) x1--;
      for (int x = x0; x <= x1; x++) ok &= px(f[i], r, x) > kLit;
      ok &= px(f[i], r, 0) < kDark && px(f[i], r, 719) < kDark;
      left = std::min(left, x0);
      right = std::max(right, x1);
    }
    ok &= lit == 240 && last - first == 239 && px(f[i], 0, 360) < kDark;
    if (first == 1 || first == 2) tops[first - 1]++;
    else ok = false;
  }
  ok &= tops[0] > 0 && tops[1] > 0;  // both fields: the one with its picture a line lower reaches the last row
  CHECK(ok);
  if (shown(ok))
    std::fprintf(stderr, "  %zu frames: picture from row 1 in %d, from row 2 in %d; lit columns %d..%d\n", f.size(), tops[0],
                 tops[1], left, right);
}

// ---------------------------------------------------------------------------------------- level jumps

// The whole signal, sync and picture alike, moved by by(seconds) MHz. A transmitter whose video input is AC-coupled
// does that when the picture's brightness changes: seen from a camera pointed at a light flashing at 7 Hz, which
// moved the sync by 1.3 times its depth with every flash (a Pixel 8 Pro's log, 2026-11-25).
static Signal moved(Signal s, const std::function<double(double)> &by) {
  for (size_t i = 0; i < s.d.size(); i++) s.d[i] += static_cast<float>(by(static_cast<double>(i) / kFs));
  return s;
}

// by() for a light flashing at 7 Hz: the signal down by mhz while it is lit (the second half of each flash), and
// each move taking tau seconds (an RC coupling's exponential; 0: at once).
static std::function<double(double)> flashing(double mhz, double tau) {
  return [=](double t) {
    const double ph = t * 7 - std::floor(t * 7);  // 0..1 through a flash
    if (t * 7 < 0.5) return 0.0;                  // not lit before the first flash
    const bool lit = ph >= 0.5;
    const double since = (lit ? ph - 0.5 : ph) / 7, to = lit ? -mhz : 0, from = lit ? 0 : -mhz;
    return tau > 0 ? to + (from - to) * std::exp(-since / tau) : to;
  };
}

static constexpr int kJumpsASecond = 13;  // at 7 Hz, the first after half a flash

// The lock holds through them, whichever way the signal moves, by less or more than the sync depth, at once or
// over a few milliseconds: the line grid stays, no field is started that is none, and all but a few lines at each
// jump find their hsync. (A jump that lands on the lines of a vertical sync hides it: they have no hsync to read
// the new levels from, and are over before the lines after them have said. The flywheel begins that field.)
static void the_levels_jump_with_a_flashing_light() {
  const Signal plain = video(1.0, on_the_grid, nullptr);
  const DecoderStats steady = decode(plain);
  CHECK(steady.acquisitions == 1 && steady.losses == 0);
  for (const double depths : {0.6, 1.3, 2.0, -0.6, -1.3, -2.0})
    for (const double tau : {0.0, 0.5e-3, 2e-3, 5e-3}) {
      const DecoderStats st = decode(moved(plain, flashing(depths * (kBlank - kTip), tau)));
      const long long missed = static_cast<long long>(steady.lines_locked) - static_cast<long long>(st.lines_locked);
      const bool ok = st.acquisitions == 1 && st.losses == 0 && st.rephases == 0 && st.fields == steady.fields &&
                      missed <= kJumpsASecond * 8 &&
                      (tau > 0 || st.level_jumps == kJumpsASecond);  // (a slow move is partly followed without)
      CHECK(ok);
      if (shown(ok))
        std::fprintf(stderr, "  %+.1f depths over %.1f ms: %llu acquisitions, %llu losses, %llu re-phases, %llu fields "
                     "(steady: %llu), %lld lines without their hsync, %llu level jumps\n", depths, tau * 1e3,
                     (unsigned long long)st.acquisitions, (unsigned long long)st.losses,
                     (unsigned long long)st.rephases, (unsigned long long)st.fields,
                     (unsigned long long)steady.fields, missed, (unsigned long long)st.level_jumps);
    }
}

// And the picture keeps its brightness: its grey is drawn against the levels as they are after the jump, the lines
// that showed the jump against their own.
static void the_picture_keeps_its_grey_through_a_jump() {
  const Signal plain = video(1.0, on_the_grid, nullptr);
  const auto mid = [](const Picture &p, int row) { return p.px.data() + (static_cast<size_t>(row) * 720 + 360) * 4; };
  const std::vector<Picture> steady = frames_of(plain, PictureOpts{});
  CHECK(steady.size() >= 50);
  if (steady.size() < 50) return;
  const uint8_t grey[3] = {mid(steady[20], 240)[0], mid(steady[20], 240)[1], mid(steady[20], 240)[2]};
  const auto off_rows = [&](const std::vector<Picture> &f) {
    int off = 0;
    for (size_t i = 4; i < f.size(); i++)
      for (int row = 16; row < 464; row++)
        for (int c = 0; c < 3; c++)
          if (std::abs(mid(f[i], row)[c] - grey[c]) > 6) { off++; break; }
    return off;
  };
  CHECK(off_rows(steady) == 0);
  for (const double depths : {1.3, -1.3}) {
    const std::vector<Picture> f = frames_of(moved(plain, flashing(depths * (kBlank - kTip), 0)), PictureOpts{});
    const int off = off_rows(f);
    // the line the jump is in is off from there on; a field's line is two of the frame's, and smooth lines spread
    // it over one more either side
    const bool ok = f.size() == steady.size() && off <= kJumpsASecond * 4;
    CHECK(ok);
    if (shown(ok))
      std::fprintf(stderr, "  %+.1f depths: %zu frames (steady: %zu), %d rows off their grey\n", depths, f.size(),
                          steady.size(), off);
  }
}

// The same AC coupling under a bright sky over dark ground: the levels slide down through the upper part of every
// field and up again through the lower, by most of a sync depth (one camera: 0.85 depths, a hundredth of the
// depth a line). Followed line by line there is nothing to jump to: the lock holds, no jump is counted, and the
// picture keeps its grey all the way down. Without the following (follow_levels off) the kept levels are a
// quarter of the depth behind before anything is done about it, and rows are off their grey by the hundred.
static std::function<double(double)> sliding(double mhz) {
  return [=](double t) {
    const double ph = t * 59.94 - std::floor(t * 59.94);  // 0..1 through a field
    return -mhz * (ph < 0.45 ? ph / 0.45 : (1 - ph) / 0.55);
  };
}
static void the_levels_slide_down_every_field() {
  const Signal plain = video(1.0, on_the_grid, nullptr);
  const Watched base = watched(plain, PictureOpts{});
  const DecoderStats &steady = base.st;
  const std::vector<Picture> &still = base.pics;
  const auto mid = [](const Picture &p, int row) { return p.px.data() + (static_cast<size_t>(row) * 720 + 360) * 4; };
  CHECK(still.size() >= 50);
  if (still.size() < 50) return;
  const uint8_t grey[3] = {mid(still[20], 240)[0], mid(still[20], 240)[1], mid(still[20], 240)[2]};
  const auto off_rows = [&](const std::vector<Picture> &f) {
    int off = 0;
    for (size_t i = 4; i < f.size(); i++)
      for (int row = 16; row < 464; row++)
        for (int c = 0; c < 3; c++)
          if (std::abs(mid(f[i], row)[c] - grey[c]) > 8) { off++; break; }
    return off;
  };
  for (const double depths : {0.5, 0.85, 1.2}) {
    const Signal s = moved(plain, sliding(depths * (kBlank - kTip)));
    const Watched w = watched(s, PictureOpts{});
    const DecoderStats &st = w.st;
    const std::vector<Picture> &f = w.pics, bare = frames_of(s, PictureOpts{}, nullptr, kNoLevels);
    const int off = off_rows(f), off_bare = off_rows(bare);
    const long long missed = static_cast<long long>(steady.lines_locked) - static_cast<long long>(st.lines_locked);
    const bool ok = st.acquisitions == 1 && st.losses == 0 && st.rephases == 0 && st.fields == steady.fields &&
                    st.level_jumps <= 1 && missed <= 64 && f.size() == still.size() && off == 0 &&
                    (depths < 0.8 || off_bare > 2000 || bare.size() + 10 < still.size());
    CHECK(ok);
    if (shown(ok))
      std::fprintf(stderr, "  %.2f depths down and up a field: %llu losses, %llu re-phases, %llu fields (steady: %llu), "
                   "%lld lines without their hsync, %llu level jumps, %zu pictures (steady: %zu), %d rows off their "
                   "grey (without the following: %d, in %zu pictures)\n", depths, (unsigned long long)st.losses,
                   (unsigned long long)st.rephases, (unsigned long long)st.fields, (unsigned long long)steady.fields,
                   missed, (unsigned long long)st.level_jumps, f.size(), still.size(), off, off_bare, bare.size());
  }
}

// ---------------------------------------------------------------------------------------- the vertical flywheel

// The rhythm by itself (field_rhythm.h), on line numbers alone: where a field begins for the starts found, or for
// none found. NTSC: an odd field (kind 0) of 262 lines, then an even one (kind 1) of 263.
static void the_rhythm_on_line_numbers() {
  using Start = std::optional<FieldStart>;
  const int64_t lines = 262;
  const FieldStart none{-1, 0}, odd{0, 100}, even{1, 362}, next_odd{0, 625};
  {
    FieldRhythm r;
    CHECK(r.overdue(none, 5000) == std::nullopt);  // no rhythm before the first start
    // the standard's rhythm is taken as read from the first start found
    CHECK(r.found(none, odd, lines) == Start(odd));
    CHECK(r.overdue(odd, even.line + 1) == std::nullopt);  // a start may yet be found a line late
    CHECK(r.overdue(odd, even.line + 2) == Start(even));   // none two lines on: the field begins where it was due
    CHECK(r.found(odd, even, lines) == Start(even));
    // a start a line or two off, or on its line as the other kind, is put where it was due
    CHECK(r.found(even, FieldStart{0, 626}, lines) == Start(next_odd));
    CHECK(r.found(even, FieldStart{0, 627}, lines) == Start(next_odd));
    CHECK(r.found(even, FieldStart{1, 625}, lines) == Start(next_odd));
    CHECK(r.found(even, FieldStart{0, 624}, lines) == Start(next_odd));
    CHECK(r.found(even, next_odd, lines) == Start(next_odd));
    // far off: passed over. The third in a row is where the field begins, and the standard's rhythm is forgotten
    CHECK(r.found(even, FieldStart{0, 500}, lines) == std::nullopt);
    CHECK(r.found(even, FieldStart{0, 501}, lines) == std::nullopt);
    CHECK(r.found(even, FieldStart{0, 502}, lines) == Start(FieldStart{0, 502}));
    CHECK(r.overdue(FieldStart{0, 502}, 5000) == std::nullopt);
    // the source's own is learnt once it is seen twice running: here fields that are all alike, 262 lines each,
    // the first of them found three fields on
    CHECK(r.found(FieldStart{0, 502}, FieldStart{0, 1288}, lines) == Start(FieldStart{0, 1288}));
    CHECK(r.overdue(FieldStart{0, 1288}, 5000) == std::nullopt);
    CHECK(r.found(FieldStart{0, 1288}, FieldStart{0, 1550}, lines) == Start(FieldStart{0, 1550}));
    CHECK(r.overdue(FieldStart{0, 1550}, 1812 + 2) == Start(FieldStart{0, 1812}));
    // ... and the standard's again when it leads from one start found to the next
    r.forget();
    CHECK(r.found(FieldStart{0, 1550}, FieldStart{1, 1812}, lines) == Start(FieldStart{1, 1812}));
    CHECK(r.overdue(FieldStart{1, 1812}, 2075 + 2) == Start(FieldStart{0, 2075}));
  }
  {
    // a jump in the stream loses the count of lines: nothing is due, and the next start found is taken as it is
    FieldRhythm r;
    CHECK(r.found(none, odd, lines) == Start(odd));
    r.forget();
    CHECK(r.overdue(odd, 5000) == std::nullopt);
    CHECK(r.found(odd, FieldStart{1, 437}, lines) == Start(FieldStart{1, 437}));
    CHECK(r.overdue(FieldStart{1, 437}, 700 + 2) == Start(FieldStart{0, 700}));
  }
  {
    // ... and in a faint signal, whose next vertical sync may be many fields off, the fields go on as they were
    // until one shows: that one is taken as it is, and the rhythm runs on from it
    FieldRhythm r;
    CHECK(r.found(none, odd, lines) == Start(odd));
    r.doubt();
    CHECK(r.overdue(odd, even.line + 2) == Start(even));
    CHECK(r.seen(even, FieldStart{0, 600}, lines, FieldRhythm::Signal::held) == Start(FieldStart{0, 600}));
    CHECK(r.overdue(FieldStart{0, 600}, 862 + 2) == Start(FieldStart{1, 862}));
    CHECK(r.seen(FieldStart{0, 600}, FieldStart{1, 880}, lines, FieldRhythm::Signal::held) == std::nullopt);  // (no longer)
  }
  {
    // Vertical syncs seen off the rhythm (FieldRhythm::seen), 15 lines early here and ten fields apart: in a faint
    // signal, which shows few of them, the second is where the fields begin; in any other it takes three, and
    // each within eight fields of the one before.
    for (const FieldRhythm::Signal signal : {FieldRhythm::Signal::held, FieldRhythm::Signal::faint, FieldRhythm::Signal::steady}) {
      const bool faint = signal != FieldRhythm::Signal::steady;
      FieldRhythm r;
      CHECK(r.found(none, odd, lines) == Start(odd));
      CHECK(r.seen(even, FieldStart{0, 610}, lines, signal) == std::nullopt);
      const Start second = r.seen(FieldStart{1, 2987}, FieldStart{0, 3235}, lines, signal);
      CHECK(second == (faint ? Start(FieldStart{0, 3235}) : std::nullopt));
    }
  }
}

// The signal with the vertical sync of some fields damaged: of its 6 half lines of broad pulses, the first
// gone(field) are blanked. 6: the field has no vertical sync; 2 or 3: it shows a line late; 1: it shows as the
// other kind of field's.
static Signal without_vertical_sync(Signal s, const std::function<int(int64_t)> &gone,
                                    int per_field = kHalfLinesPerField) {
  const int64_t fields = static_cast<int64_t>(static_cast<double>(s.d.size()) / (kT / 2)) / per_field + 1;
  for (int64_t f = 0; f < fields; f++) {
    const double t = static_cast<double>(f * per_field + 6) * (kT / 2);
    s.put(t, t + gone(f) * (kT / 2), kBlank);
  }
  return s;
}

// Two fields of three without their vertical sync: every picture comes out, and the same as with it. Interlaced
// fields, the rhythm taken as read; and fields that are all alike, a rhythm the source has to show first (its first
// few fields are begun where the standard's would be, then its own is learnt: after that its pictures are the ones
// a decoder without the flywheel draws). Without the flywheel the fields with no vertical sync are not drawn.
static void fields_coast_through_a_missing_vertical_sync() {
  for (const int per_field : {525, 524}) {
    const Signal s = moving_stripes(1.0, kNtscTv.fields_of(per_field));
    const int from = per_field == 525 ? 8 : 20;  // once the rhythm is had
    const auto two_of_three = [](int64_t f0) { return [f0](int64_t f) { return f >= f0 && f % 3 != 0 ? 6 : 0; }; };
    const Signal hit = without_vertical_sync(s, two_of_three(from), per_field);
    const std::vector<Picture> whole = frames_of(s, PictureOpts{});
    const Watched coasted = watched(hit, PictureOpts{}, nullptr, DecoderOpts{}, kLateCoasted);
    // ... and gone from the very start: the rhythm is had from the fields that are found, a few fields apart
    const DecoderStats sparse = decode(without_vertical_sync(s, two_of_three(0), per_field));
    const bool sparse_ok = sparse.frames + 30 >= whole.size() && sparse.losses == 0;
    CHECK(sparse_ok);
    if (shown(sparse_ok))
      std::fprintf(stderr, "  %d half lines a field, two vertical syncs in three gone from the start: %llu pictures of "
                   "%zu (%llu coasted)\n", per_field, (unsigned long long)sparse.frames, whole.size(),
                   (unsigned long long)sparse.fields_coasted);
    const DecoderStats &st = coasted.st;
    const DecoderStats bare = decode(hit, kNoFlywheel);
    const bool learnt = same_pictures(whole, frames_of(s, PictureOpts{}, nullptr, kNoFlywheel), 40);
    const bool ok = whole.size() >= 50 && same_pictures(whole, coasted.pics) && learnt && st.fields_coasted >= 20 &&
                    st.acquisitions == 1 && st.losses == 0 && bare.frames + 20 <= whole.size() &&
                    bare.fields_coasted == 0;
    CHECK(ok);
    if (shown(ok))
      std::fprintf(stderr, "  %d half lines a field: %zu pictures (the last 40 as without the flywheel: %d), %zu with "
                   "two vertical syncs in three gone (%llu coasted), %llu without the flywheel\n", per_field,
                   whole.size(), learnt, coasted.pics.size(), (unsigned long long)st.fields_coasted,
                   (unsigned long long)bare.frames);
  }
}

// The vertical sync damaged at its start, so that it is found a line late, or as the other kind of field's: the
// field begins where it is due all the same, as the kind it is, and the pictures are the same. Without the
// flywheel they are not: the field is drawn a line off, or into the other field's lines.
static void a_field_start_found_off_is_put_right() {
  const Signal s = moving_stripes(1.0);
  const std::vector<Picture> whole = frames_of(s, PictureOpts{});
  for (const int gone : {1, 2, 3}) {
    const Signal hit = without_vertical_sync(s, [gone](int64_t f) { return f >= 8 && f % 3 != 0 ? gone : 0; });
    const Watched w = watched(hit, PictureOpts{}, nullptr, DecoderOpts{}, kLateCoasted);
    const DecoderStats &st = w.st;
    const bool same = same_pictures(whole, w.pics);
    const bool bare = same_pictures(whole, frames_of(hit, PictureOpts{}, nullptr, kNoFlywheel, kLateCoasted));
    const bool ok = same && !bare && st.starts_put_right + st.fields_coasted >= 15 && st.losses == 0;
    CHECK(ok);
    if (shown(ok))
      std::fprintf(stderr, "  %d half lines of the vertical sync gone: pictures the same %d (without the flywheel %d), "
                   "%llu starts put right, %llu fields coasted\n", gone, same, bare,
                   (unsigned long long)st.starts_put_right, (unsigned long long)st.fields_coasted);
  }
}

// The source's fields move: 125 lines of it are cut out (a whole number of samples, so the line grid is unbroken).
// The field starts found are then all elsewhere than the rhythm says. Three of them in a row and they are
// believed: the pictures after that are the source's.
static void a_new_rhythm_is_believed() {
  const Signal s = moving_stripes(1.0);
  const size_t at = static_cast<size_t>(std::llround(40 * 125 * kT)), cut = static_cast<size_t>(std::llround(125 * kT));
  Signal moved_on;
  moved_on.d.assign(s.d.begin(), s.d.begin() + at);
  moved_on.d.insert(moved_on.d.end(), s.d.begin() + at + cut, s.d.end());
  const std::vector<Picture> whole = frames_of(s, PictureOpts{});
  const Watched w = watched(moved_on, PictureOpts{}, nullptr, DecoderOpts{}, kLateCoasted);
  const std::vector<Picture> &after = w.pics;
  const DecoderStats &st = w.st;
  const bool same = same_pictures(whole, after, 30, 3), ok = same && after.size() + 6 >= whole.size() && st.losses == 0;
  CHECK(ok);
  if (shown(ok))
    std::fprintf(stderr, "  125 lines cut out: %zu pictures (whole: %zu), the last 30 the same %d, %llu coasted\n",
                 after.size(), whole.size(), same, (unsigned long long)st.fields_coasted);
}

// The two together and each by itself, on the light flashing at 7 Hz: following the levels keeps the lock, and the
// flywheel begins the field whose vertical sync a jump landed on. The flywheel alone does not help there: with
// the lock gone at every flash there is no rhythm left to go by.
static void levels_and_flywheel_together_and_apart() {
  const Signal plain = video(1.0, on_the_grid, nullptr);
  const DecoderStats steady = decode(plain);
  for (const double depths : {1.3, -1.3, -2.0}) {
    const Signal s = moved(plain, flashing(depths * (kBlank - kTip), 0.5e-3));
    const DecoderStats both = decode(s), levels = decode(s, kNoFlywheel),
                       fly = decode(s, kNoLevels), neither = decode(s, kNeither);
    const bool ok = both.losses == 0 && both.fields == steady.fields && levels.losses == 0 &&
                    levels.fields + 1 >= steady.fields && fly.losses >= 5 && neither.losses >= 5 &&
                    fly.frames + 20 < both.frames;
    CHECK(ok);
    if (shown(ok))
      std::fprintf(stderr, "  %+.1f depths: fields / losses with both %llu / %llu, levels alone %llu / %llu, flywheel "
                   "alone %llu / %llu, neither %llu / %llu (steady: %llu)\n", depths,
                   (unsigned long long)both.fields, (unsigned long long)both.losses,
                   (unsigned long long)levels.fields, (unsigned long long)levels.losses,
                   (unsigned long long)fly.fields, (unsigned long long)fly.losses,
                   (unsigned long long)neither.fields, (unsigned long long)neither.losses,
                   (unsigned long long)steady.fields);
  }
}

// Smooth lines: a pixel made up between two field rows stays between the pixels straight above and below it, colour
// by colour, whichever of its five directions the search took. In fine texture and in noise it takes chance ones,
// which would bring values in from across an edge. A clean diagonal edge is still drawn along the diagonal.
static void smooth_lines_stay_between_their_neighbours() {
  const int W = 64, A = 16;
  const size_t rowb = static_cast<size_t>(W) * 4;
  Deinterlacer deint;
  std::vector<uint8_t> field(rowb * A), frame(rowb * 2 * A);
  const auto line = [&](int y) { return frame.data() + y * rowb; };
  // The frame smooth lines makes of the field; true when the field's own rows are in it as they are
  const auto smooth = [&](bool upper) {
    deint.smooth(field.data(), upper, W, A, frame.data(), 0, 2 * A);
    bool kept = true;
    for (int y = upper ? 0 : 1; y < 2 * A; y += 2)
      kept &= std::equal(line(y), line(y) + rowb, field.data() + (y >> 1) * rowb);
    return kept;
  };
  // The bytes of the lines made up that are outside the frame lines above and below them (the field's rows; at the
  // frame's edge, the one there is)
  const auto outside = [&](bool upper) {
    int n = 0;
    for (int y = upper ? 1 : 0; y < 2 * A; y += 2) {
      const uint8_t *above = line(y > 0 ? y - 1 : y + 1), *below = line(y < 2 * A - 1 ? y + 1 : y - 1);
      for (size_t i = 0; i < rowb; i++)
        n += line(y)[i] < std::min(above[i], below[i]) || line(y)[i] > std::max(above[i], below[i]);
    }
    return n;
  };
  Noise nz{0x9e3779b97f4a7c15ull};
  for (auto &v : field) v = static_cast<uint8_t>(nz.uniform() * 256);  // texture as fine as it gets
  for (const bool upper : {true, false}) {
    CHECK(smooth(upper));
    CHECK(outside(upper) == 0);  // (the search takes chance directions here: without the clamp, ~1400 bytes are)
  }
  // A clean diagonal edge, dark to bright, 2 pixels further left at each field row. Each line made up between two
  // rows has it halfway between theirs, at full contrast: a diagonal, where doubled lines would make a staircase.
  for (int r = 0; r < A; r++)
    for (int x = 0; x < W; x++)
      for (int c = 0; c < 4; c++) field[r * rowb + x * 4 + c] = x + 2 * r < 48 ? 30 : 220;
  const auto edge = [&](int y) {  // a frame line's first bright pixel
    int x = 0;
    while (x < W && line(y)[x * 4] == 30) x++;
    return x;
  };
  for (const bool upper : {true, false}) {
    CHECK(smooth(upper));
    bool diagonal = true;
    for (int y = upper ? 1 : 2; y < 2 * A - 1; y += 2) {  // the lines made up with a row above and below
      const int e = (edge(y - 1) + edge(y + 1)) / 2;
      for (int x = 0; x < W; x++)
        for (int c = 0; c < 4; c++) diagonal &= line(y)[x * 4 + c] == (x < e ? 30 : 220);
    }
    CHECK(diagonal);
  }
}

// Smooth lines against the same frame worked out one pixel at a time, as deinterlace.h has it: for each pixel of a
// line made up, the direction of the five (those that stay inside the row) whose two brightnesses (R + 2 G + B)
// are nearest, straight down at an advantage, the first of them in a tie; per byte the mean of the two pixels
// that way, kept between the pixels straight above and below. Byte for byte the same: for noise (every direction
// taken), a soft slope (straight down throughout), a slope with noise and edges in it (both in one row), for rows
// shorter and longer than the Deinterlacer's passes of 16 and of 4 pixels, both fields, and a frame put together in
// strips.
static void smooth_lines_pixel_by_pixel() {
  const auto reference = [](const std::vector<uint8_t> &f, bool upper, int W, int A) {
    std::vector<uint8_t> out(static_cast<size_t>(W) * 4 * 2 * A);
    const auto px = [&](int r, int x) { return f.data() + (static_cast<size_t>(r) * W + x) * 4; };
    const auto lum = [&](int r, int x) { return px(r, x)[0] + 2 * px(r, x)[1] + px(r, x)[2]; };
    for (int y = 0; y < 2 * A; y++) {
      uint8_t *o = out.data() + static_cast<size_t>(y) * W * 4;
      const int r = y >> 1;
      if ((y & 1) == (upper ? 0 : 1)) {  // one of the field's own rows
        std::copy(px(r, 0), px(r, 0) + W * 4, o);
        continue;
      }
      const int rp = upper ? r : std::max(r - 1, 0), rq = upper ? std::min(r + 1, A - 1) : r;
      for (int x = 0; x < W; x++) {
        int best = 0, cost = 1 << 30;
        for (int d = -2; d <= 2; d++) {
          if (x + d < 0 || x + d >= W || x - d < 0 || x - d >= W) continue;
          const int c = std::abs(lum(rp, x + d) - lum(rq, x - d)) + (d ? 24 + 8 * std::abs(d) : 0);
          if (c < cost) cost = c, best = d;
        }
        for (int c = 0; c < 4; c++) {
          const int above = px(rp, x)[c], below = px(rq, x)[c];
          const int mean = (px(rp, x + best)[c] + px(rq, x - best)[c] + 1) / 2;
          o[x * 4 + c] = static_cast<uint8_t>(std::clamp(mean, std::min(above, below), std::max(above, below)));
        }
      }
    }
    return out;
  };
  Noise nz{0x2545f4914f6cdd1dull};
  Deinterlacer deint;
  int frames = 0, off = 0, strips_off = 0;
  for (const int W : {1, 2, 3, 4, 5, 6, 7, 9, 17, 18, 19, 21, 22, 23, 37, 64, 720}) {
    for (const int A : {1, 2, 7}) {
      for (int kind = 0; kind < 4; kind++) {
        std::vector<uint8_t> field(static_cast<size_t>(W) * 4 * A);
        for (int r = 0; r < A; r++) {
          for (int x = 0; x < W; x++) {
            uint8_t *p = field.data() + (static_cast<size_t>(r) * W + x) * 4;
            const bool noisy = kind == 0 || (kind == 2 && x % 48 >= 24) || (kind == 3 && nz.uniform() < 0.03);
            const bool edge = kind >= 2 && (x + 2 * r) % 40 < 3;
            for (int c = 0; c < 4; c++) {
              const double slope = 40 + 150.0 * x / W + 6 * r + 10 * c;
              p[c] = static_cast<uint8_t>(noisy ? nz.uniform() * 256 : edge ? 250 - 60 * c : slope);
            }
          }
        }
        for (const bool upper : {true, false}) {
          const std::vector<uint8_t> want = reference(field, upper, W, A);
          std::vector<uint8_t> whole(want.size(), 0x55), parts(want.size(), 0xaa);
          deint.smooth(field.data(), upper, W, A, whole.data(), 0, 2 * A);
          for (int y = 0; y < 2 * A; y += 3) deint.smooth(field.data(), upper, W, A, parts.data(), y, y + 3);
          frames++;
          off += whole != want;
          strips_off += parts != want;
        }
      }
    }
  }
  CHECK(frames == 17 * 3 * 4 * 2 && off == 0);
  CHECK(strips_off == 0);
  if (shown(off == 0 && strips_off == 0))
    std::fprintf(stderr, "  smooth lines: %d frames, %d differ from the pixel-by-pixel frame, %d in strips\n", frames, off,
                 strips_off);
}

// ---------------------------------------------------------------------------------------- the comb filter

// Stripes as fine as the subcarrier, the same on every line, are brightness: colour is the other way round on the
// next line (PAL: on the next but one). The notch chain cannot tell (it takes them out of the brightness and draws
// them as colour); the comb filter, with the lines above and below to go by (PAL: two above and two below), keeps
// them as the grey stripes they are. (The decoder finds which standard it is by itself.)
static void stripes_at_the_subcarrier_stay_brightness() {
  for (const Tv *tv : kBothTv) {
    const Signal s = colour_video(*tv, 0.2, [&](double us) {
      return Yuv{1.5 + (us > 20 && us < 50 ? 0.8 * std::sin(2 * M_PI * tv->sub_hz * 1e-6 * us) : 0.0), 0, 0};
    });
    const Watched comb = watched(s, kComb), notch = watched(s, PictureOpts{});
    CHECK(std::string_view(comb.st.std_name) == tv->std.name && comb.st.acquisitions == 1 && comb.st.losses == 0);
    CHECK(comb.st.std_field_hz == tv->std.field_hz());
    CHECK(comb.st.colour && notch.st.colour);
    CHECK(comb.pics.size() >= tv->fields(0.2 - kLockS) && comb.pics.size() == notch.pics.size());
    if (comb.pics.empty() || notch.pics.empty()) continue;
    const Stretch c = stretch(comb.pics.back(), 24, 46, tv->std), n = stretch(notch.pics.back(), 24, 46, tv->std);
    // (0.8 MHz each way is 41 of 255 levels: a ripple of 29 when all of it is drawn)
    const bool ok = c.ripple > 24 && c.tint < 3 && n.ripple < 6 && n.tint > 20;
    CHECK(ok);
    if (shown(ok))
      std::fprintf(stderr, "  %s, stripes at the subcarrier: with the comb filter ripple %.1f, from grey %.1f; with the "
                   "notch chain %.1f, %.1f\n", tv->std.name, c.ripple, c.tint, n.ripple, n.tint);
  }
}

// 0.4 s of the colour bars (bar_video, decoder_tests.h), and what a decoder makes of that with the comb filter and
// with the notch chain (made once for each standard)
struct Bars {
  Signal s;
  Watched comb, notch;
};
static const Bars &bars(const Tv &tv) {
  static std::map<const Tv *, Bars> made;
  auto at = made.find(&tv);
  if (at == made.end()) {
    Signal s = bar_video(tv, 0.4);
    Watched comb = watched(s, kComb), notch = watched(s, PictureOpts{});
    at = made.emplace(&tv, Bars{std::move(s), std::move(comb), std::move(notch)}).first;
  }
  return at->second;
}
// Flat colours come out at the colours that were sent, flat, with the comb filter and without: the comb is another
// way to the same picture, not another picture.
static void flat_colours_come_out_as_sent() {
  for (const Tv *tv : kBothTv)
    for (const bool on : {true, false}) {
      const Watched &w = on ? bars(*tv).comb : bars(*tv).notch;
      CHECK(w.st.colour && w.st.losses == 0);
      if (w.pics.empty()) continue;
      for (int bar = 0; bar < 5; bar++) {
        const BarDrawn d = bar_drawn(w.pics.back(), *tv, bar);
        const bool ok = d.off < 2 && d.m.ripple < 2;
        CHECK(ok);
        if (shown(ok))
          std::fprintf(stderr, "  %s bar %d, comb filter %s: drawn %.0f %.0f %.0f (ripple %.1f), sent %.0f %.0f %.0f: "
                       "off by %.1f\n", tv->std.name, bar, on ? "on" : "off", d.m.r, d.m.g, d.m.b, d.m.ripple, d.r, d.g,
                       d.b, d.off);
      }
    }
}

// Behind the front end's channel filter a weak signal's burst comes out smaller, and its colours with it. The filter
// is 6 sync depths wide round the middle of the signal's swing, and of PAL's subcarrier on the burst it cuts most of
// the side below blanking: at 8 MHz (a sync 1.31 MHz deep, as shallow as a PAL transmitter's comes) a third of the
// burst is left. The colour killer still takes that for a burst (more than 0.08 of the sync depth; a whole one is a
// quarter), and the comb filter keeps the colour on as the notch chain does, at the colours sent. (The comb filter's
// way to the burst has the resampler onto the pixel grid in it, whose edge is not far above PAL's subcarrier: it
// keeps 0.92 of the burst, and of the picture's colour as much. The killer goes by the burst's size in the signal,
// which the separator gives back: LineSeparator::burst_of.)
static void a_third_of_the_burst_keeps_the_colour() {
  for (const Tv *tv : kBothTv) {
    const Signal s = bar_video(*tv, 0.3, 1.0 / 3);
    for (const bool on : {true, false}) {
      const Watched w = watched(s, on ? kComb : PictureOpts{});
      CHECK(w.st.acquisitions == 1 && w.st.losses == 0 && !w.pics.empty());
      if (w.pics.empty()) continue;
      const double off = bars_off(w.pics.back(), *tv);
      const bool ok = w.st.colour && off < 2;
      CHECK(ok);
      if (shown(ok))
        std::fprintf(stderr, "  %s, a third of the burst, comb filter %s: colour %s, the bars at most %.1f off the "
                     "colours sent\n", tv->std.name, on ? "on" : "off", w.st.colour ? "on" : "off", off);
    }
  }
}

// The comb filter switched on and off again while the decoder runs: the lock is kept, no picture is lost, the
// pictures up to the first change are the notch chain's to the byte, and from the second picture after a change
// they are what a decoder makes that had the switch that way all along.
static void the_comb_comes_and_goes_while_decoding() {
  constexpr double kOn = 0.15, kOff = 0.28, kSettled = 2 / 59.94;  // seconds
  const Signal &s = bars(kNtscTv).s;
  std::vector<Picture> got;
  FrontEnd fe(kFs, 0, [&](const Frame &f) {
    const size_t bytes = static_cast<size_t>(f.width) * f.height * 4;
    if (f.finished()) got.push_back(Picture{std::vector<uint8_t>(f.data, f.data + bytes), f.times});
  }, DecoderOpts{}, PictureOpts{});
  feed(fe, s, [&](size_t at) {
    const double t = static_cast<double>(at) / kFs;
    fe.set_picture(t >= kOn && t < kOff ? kComb : PictureOpts{});
  });
  const DecoderStats st = fe.stats();
  const std::vector<Picture> &comb = bars(kNtscTv).comb.pics, &notch = bars(kNtscTv).notch.pics;
  CHECK(st.acquisitions == 1 && st.losses == 0 && st.colour);
  CHECK(got.size() >= 16 && got.size() == comb.size() && got.size() == notch.size());
  if (got.size() != comb.size() || got.size() != notch.size()) return;
  const auto furthest = [](const Picture &a, const Picture &b) {
    int d = 0;
    for (size_t k = 0; k < a.px.size(); k++) d = std::max(d, std::abs(a.px[k] - b.px[k]));
    return d;
  };
  int before = 0, on = 0, off = 0;  // pictures checked in each stretch
  bool ok = true;
  for (size_t i = 0; i < got.size(); i++) {
    const double t = got[i].times.t_last - kT0;  // when its last line was taken
    const int dc = furthest(got[i], comb[i]), dn = furthest(got[i], notch[i]);
    bool good = true;
    if (t < kOn) before++, good = dn == 0;
    else if (t >= kOn + kSettled && t < kOff) on++, good = dc <= 3;
    else if (t >= kOff + kSettled) off++, good = dn <= 3;
    ok &= good;
    if (shown(good))
      std::fprintf(stderr, "  picture %zu (%.3f s): furthest from the comb filter's %d levels, from the notch chain's "
                   "%d\n", i, t, dc, dn);
  }
  CHECK(ok);
  CHECK(before >= 3 && on >= 4 && off >= 4);
}

// The filters run a piece of samples ahead of the pulse tracking, and a change to them falls on a sample inside a
// piece: the standard, found as the decoder locks on (PAL), and the comb filter, switched on or off at a line's
// start. It is taken back to that sample (Decoder::filters_change), so where the pieces fall makes no difference:
// blocks of 300 samples (a piece each) give the same pictures as blocks of 4096 (pieces of 512), with the comb
// filter switched every 15 ms. To the byte without fast-math; with it (the decoder's own flags) a filter's last bits
// change where a run of it ends, as they did when the filters followed the tracking: by a level at most.
static void the_pieces_do_not_show_in_the_picture() {
  constexpr size_t kSwitch = 307200;  // samples between switches: a block start in both
  DecoderOpts o;
  o.channel_filter = false;  // (it is steered block by block)
  for (const Tv *tv : kBothTv) {
    const Signal &s = bars(*tv).s;
    std::vector<std::vector<uint8_t>> got[2];
    DecoderStats st[2];
    for (int k = 0; k < 2; k++) {
      FrontEnd fe(kFs, 0, [&](const Frame &f) {
        if (f.finished()) got[k].emplace_back(f.data, f.data + static_cast<size_t>(f.width) * f.height * 4);
      }, o, PictureOpts{});
      feed(fe, s, [&](size_t at) { fe.set_picture(at / kSwitch % 2 ? kComb : PictureOpts{}); }, k ? 300 : 4096);
      st[k] = fe.stats();
    }
    CHECK(std::string_view(st[1].std_name) == tv->std.name && st[1].acquisitions == 1 && st[1].losses == 0);
    int furthest = 0;
    size_t differ = 0;
    for (size_t i = 0; i < std::min(got[0].size(), got[1].size()); i++)
      for (size_t q = 0; q < got[0][i].size(); q++) {
        const int d = std::abs(got[0][i][q] - got[1][i][q]);
        furthest = std::max(furthest, d);
        differ += d > 0;
      }
    const bool ok = got[0].size() >= 16 && got[0].size() == got[1].size() && furthest <= 1;
    CHECK(ok);
    if (shown(ok))
      std::fprintf(stderr, "  %s: %zu pictures in blocks of 4096, %zu in blocks of 300: %zu bytes differ, by %d at "
                   "most\n", tv->std.name, got[0].size(), got[1].size(), differ, furthest);
  }
}

// With the comb filter the sync path's low-pass goes four samples a step (FourAhead): the same filter in another
// order of arithmetic. Its outputs are the section's own, a sample at a time, to 5 millionths of a MHz at the
// decoder's 20 MS/s (22 at 40 MS/s, where the section's state is larger against what it gives; the levels it is
// read against are half a MHz and more apart), with a state the section's own steps go on from; and through
// PictureFilters the sync path is that low-pass and the middle one of three, the same to the last bit however the
// samples are cut into pieces where a four ends, and as near as that cut anywhere.
static void the_sync_path_four_samples_a_step() {
  // discriminator output as the sync path has it: a level, a pulse every so often, noise as large as both (MHz)
  std::vector<float> d(200000);
  unsigned seed = 12345;
  for (size_t i = 0; i < d.size(); i++) {
    seed = seed * 1664525u + 1013904223u;
    d[i] = (i % 1271 < 94 ? -3.3f : -1.2f) + 5.f * (static_cast<float>(seed >> 8) / 16777216.f - 0.5f);
  }
  constexpr float kNear = 2e-5f, kNearAnyRate = 1e-4f;
  for (const double fs : {10e6, 20e6, 40e6}) {
    Biquad one, four;
    one.design(1.0e6, fs);
    four = one;
    FourAhead ahead;
    ahead.design(one);
    std::vector<float> y1(d.size()), y4(d.size());
    for (size_t i = 0; i < d.size(); i++) y1[i] = one.run(d[i]);
    // (in pieces of every length from 1 to 511: the samples before a piece's first four and behind its last go
    // through the section's own steps)
    for (size_t at = 0, piece = 1; at < d.size(); at += piece, piece = piece % 511 + 1) {
      const size_t n = std::min(piece, d.size() - at);
      ahead.run(four, d.data() + at, n, y4.data() + at, at);
    }
    float worst = 0;
    for (size_t i = 0; i < d.size(); i++) worst = std::max(worst, std::fabs(y1[i] - y4[i]));
    const bool ok = worst < (fs == 20e6 ? kNear : kNearAnyRate);
    CHECK(ok);
    if (shown(ok))
      std::fprintf(stderr, "  %.0f MS/s: four samples a step, %.2g MHz from one at a time at most\n", fs / 1e6,
                   worst);
  }
  // through the filters, raw: in pieces of 512, of 300 (a four ends where each does) and of 301
  const auto sync_of = [&](size_t piece) {
    PictureFilters f(20e6, true);
    SampleRings R;
    std::vector<float> m(d.size());
    for (size_t at = 0; at < d.size(); at += piece) {
      const size_t n = std::min(piece, d.size() - at);
      f.run(R, d.data() + at, n, m.data() + at, true, true);
    }
    return m;
  };
  const std::vector<float> m512 = sync_of(512), m300 = sync_of(300), m301 = sync_of(301);
  CHECK(m512 == m300);
  Biquad lp;
  lp.design(1.0e6, 20e6);
  float a = 0, b = 0, worst = 0, worst301 = 0;  // the last two of the low-pass (a: the later)
  for (size_t i = 0; i < d.size(); i++) {
    const float y = lp.run(d[i]);
    const float mid = std::max(std::min(a, b), std::min(std::max(a, b), y));
    b = a, a = y;
    worst = std::max(worst, std::fabs(m512[i] - mid));
    worst301 = std::max(worst301, std::fabs(m301[i] - mid));
  }
  const bool ok = worst < kNear && worst301 < kNear;
  CHECK(ok);
  if (shown(ok))
    std::fprintf(stderr, "  the sync path with the comb filter: %.2g MHz from a sample at a time at most (pieces of "
                 "301: %.2g)\n", worst, worst301);
}

// ---------------------------------------------------------------------------------------- black and white

// PictureLevels by itself: the same line over and over in a ring, its picture two levels side by side (a and b, in
// black-to-white units: 0 at blanking, 1 at 2.5 sync depths), with a subcarrier of size sub on top as the comb
// filter's ring has it, and the polarity sign.
struct LevelsBench {
  SampleRings R;
  PictureLevels pl;
  double ls;
  float sign = 1;
  explicit LevelsBench(bool on = true) : pl(kFs) {
    pl.set_on(on);
    pl.set_std(kNtsc);
    R.n = SampleRings::kSize;
    ls = static_cast<double>(R.n - SampleRings::kLook + 16);
  }
  void paint(float a, float b, float sub = 0, float sgn = 1) {
    sign = sgn;
    const double T = kNtscTv.line_us * kUs, w0 = kNtsc.window.start_us * kUs, w = kNtsc.window.width_us * kUs;
    const float depth = kBlank - kTip, white = 2.5f * depth;
    for (size_t i = 0; i < R.luma.size(); i++) {
      const double x = std::fmod(static_cast<double>(i) - ls + 16 * T, T);
      const float y = x < w0 || x >= w0 + w ? 0.f : x < w0 + w / 2 ? a : b;
      const double sc = std::sin(2 * M_PI * kNtsc.fsc * static_cast<double>(i) / kFs);
      R.luma[i] = sgn * (kBlank + white * (y + sub * static_cast<float>(sc)));
    }
  }
  // n updates' worth of lines (an update is every other line of kUpdateLines * 2), with the sync's snr, held or not
  // by the hold, and locked or not
  void run(int n, float snr = 100, bool held = false, bool locked = true) {
    for (int k = 0; k < 2 * PictureLevels::kUpdateLines * n; k++)
      pl.line(R, ls, sign, {kTip, kBlank}, locked, held, snr);
  }
  // as many updates' worth of lines as s seconds of NTSC
  static int updates_in(double s) {
    return static_cast<int>(std::ceil(s * 1e6 / kNtsc.T_us / (2 * PictureLevels::kUpdateLines)));
  }
  // drawn with black and white (or with the camera's range: camera)
  bool near(float black, float white, float within = 0.012f, bool camera = false) const {
    const float b = camera ? pl.camera_black() : pl.black(), w = camera ? pl.camera_white() : pl.white();
    return std::fabs(b - black) <= within && std::fabs(w - white) <= within;
  }
};

// The picture's darkest and brightest go to black and white; a picture of a narrow range is stretched no more than
// 1 / kMinSpan, and black is no higher than kBlackHi. Either polarity.
static void the_picture_gets_its_own_black_and_white() {
  struct Case {
    float a, b, sign, black, white;
  };
  constexpr float kHi = PictureLevels::kBlackHi, kSpan = PictureLevels::kMinSpan;
  for (const Case &c : {Case{0.1f, 0.85f, 1, 0.1f, 0.85f}, Case{0.1f, 0.85f, -1, 0.1f, 0.85f},
                        Case{-0.05f, 1.3f, 1, -0.05f, 1.3f}, Case{0.25f, 0.5f, 1, 0.25f, 0.25f + kSpan},
                        Case{0.45f, 0.55f, 1, kHi, kHi + kSpan}}) {
    LevelsBench b;
    b.paint(c.a, c.b, 0, c.sign);
    b.run(100);
    const bool ok = b.near(c.black, c.white) && b.pl.gain() <= 1 / kSpan + 1e-3f;
    CHECK(ok);
    if (shown(ok))
      std::fprintf(stderr, "  picture %.2f / %.2f (sign %+.0f): black %.3f white %.3f (want %.2f, %.2f)\n", c.a, c.b,
                   c.sign, b.pl.black(), b.pl.white(), c.black, c.white);
  }
}

// The camera's range only widens: a brighter sky and a darker shadow within a tenth of a second, and a dull scene
// after them leaves it where it was. A single field brighter and darker does not widen it, nor does a picture
// seen while the sync is strong but not clean (under kLearnSnr), though the range is in use then.
static void the_camera_range_only_widens() {
  LevelsBench b;
  b.paint(0.1f, 0.85f);
  b.run(100);
  b.paint(-0.05f, 1.3f);
  b.run(1);
  b.paint(0.1f, 0.85f);
  b.run(10);
  const bool flash = b.near(0.1f, 0.85f);
  b.paint(-0.05f, 1.3f);
  b.run(LevelsBench::updates_in(0.1));
  const float out_black = b.pl.black(), out_white = b.pl.white();
  const bool out = out_white >= 1.25f && out_black <= -0.03f;
  b.paint(0.1f, 0.85f);
  b.run(2000);
  const bool kept = b.near(out_black, out_white, 0.001f);
  b.paint(-0.09f, 1.45f);
  b.run(100, PictureLevels::kLearnSnr - 1);
  const bool unclean = b.near(out_black, out_white, 0.001f);
  CHECK(flash && out && kept && unclean);
  if (shown(flash && out && kept && unclean))
    std::fprintf(stderr, "  a field's flash left alone %d, out in 0.1 s %d (black %.3f white %.3f), kept through a "
                 "dull scene %d (%.3f, %.3f), not by a picture under kLearnSnr %d\n",
                 flash, out, out_black, out_white, kept, b.pl.black(), b.pl.white(), unclean);

  LevelsBench unlocked;
  unlocked.paint(0.1f, 0.85f);
  unlocked.run(500, 100, false, false);
  LevelsBench off(false);
  off.paint(0.1f, 0.85f);
  off.run(500);
  CHECK(unlocked.near(0, 1, 0) && off.near(0, 1, 0) && off.pl.gain() == 1);
}

// On a weak signal (a noisy sync, or the hold carrying the lines) the learned range stays in use, and nothing is
// learned. Lines clean for less than an update at a time, between weak ones, teach nothing either.
static void a_weak_signal_keeps_the_range_but_teaches_nothing() {
  for (const bool by_hold : {false, true}) {
    LevelsBench b;
    b.paint(0.1f, 0.85f);
    b.run(100);
    const bool learned = b.near(0.1f, 0.85f);
    b.paint(-0.09f, 1.45f);  // (not learned: the signal is weak)
    b.run(200, by_hold ? 100 : 1, by_hold);
    const bool kept = b.near(0.1f, 0.85f);
    // clean for half an update at a time, between weak lines: never an update
    for (int n = 0; n < 200; n++) {
      for (int k = 0; k < PictureLevels::kUpdateLines; k++)
        b.pl.line(b.R, b.ls, b.sign, {kTip, kBlank}, true, false, 100);
      b.pl.line(b.R, b.ls, b.sign, {kTip, kBlank}, true, by_hold, by_hold ? 100 : 1);
    }
    const bool unmixed = b.near(0.1f, 0.85f);
    CHECK(learned && kept && unmixed);
    if (shown(learned && kept && unmixed))
      std::fprintf(stderr, "  weak by %s: learned %d, kept in use %d, half an update not mixed in %d (%.3f, %.3f)\n",
                   by_hold ? "the hold" : "the snr", learned, kept, unmixed, b.pl.black(), b.pl.white());
  }
}

// Auto levels switched off: the standard's levels at once, and nothing learned meanwhile; on again, the
// range as it was learned, back within kInS.
static void switched_off_and_on_again() {
  LevelsBench b;
  b.paint(0.1f, 0.85f);
  b.run(100);
  const bool learned = b.near(0.1f, 0.85f);
  b.pl.set_on(false);
  b.pl.line(b.R, b.ls, b.sign, {kTip, kBlank}, true, false, 100);
  const bool off_at_once = b.near(0, 1, 0) && b.pl.gain() == 1;
  b.paint(-0.09f, 1.45f);  // (not learned: off)
  b.run(100);
  const bool off = b.near(0, 1, 0) && b.near(0.1f, 0.85f, 0.012f, true);
  b.pl.set_on(true);
  b.paint(0.1f, 0.85f);
  b.run(1);
  const bool easing = b.pl.black() > 0 && b.pl.black() < 0.09f;
  b.run(LevelsBench::updates_in(PictureLevels::kInS));
  const bool back = b.near(0.1f, 0.85f);
  CHECK(learned && off_at_once && off && easing && back);
  if (shown(learned && off_at_once && off && easing && back))
    std::fprintf(stderr, "  learned %d, off at once %d, nothing learned while off %d, eased in %d, back %d "
                 "(%.3f, %.3f)\n",
                 learned, off_at_once, off, easing, back, b.pl.black(), b.pl.white());
}

// The comb filter's ring has the colour in with the brightness: each point is the mean over a subcarrier period,
// and a subcarrier a seventh of the range big moves the points by little.
static void the_colour_does_not_move_the_points() {
  LevelsBench b;
  b.paint(0.1f, 0.85f, 0.15f);
  b.run(100);
  const bool ok = b.near(0.1f, 0.85f, 0.03f);
  CHECK(ok);
  if (shown(ok))
    std::fprintf(stderr, "  with a subcarrier of 0.15: black %.3f white %.3f\n", b.pl.black(), b.pl.white());
}

// Through the decoder: a picture brighter than the standard's white (as a camera that overshoots it sends) keeps
// its highlights apart, both ways of drawing, within a second; with the standard's levels they are one white.
static void highlights_over_the_standard_white_are_kept() {
  constexpr float kWhite = 2.5f * (kBlank - kTip);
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

int main() {
  if (std::getenv("KP_TEST_DEBUG")) set_log_debug(true);
  locks_on_a_clean_signal();
  a_dip_ahead_of_the_hsync();
  a_gap_in_the_hsync();
  a_step_in_the_line_timing();
  strips_add_up_to_the_frames();
  kept_pictures_leave_the_strips_whole();
  frames_say_when_their_lines_were_taken();
  the_window_keeps_the_whole_picture();
  the_levels_jump_with_a_flashing_light();
  the_picture_keeps_its_grey_through_a_jump();
  the_levels_slide_down_every_field();
  the_rhythm_on_line_numbers();
  fields_coast_through_a_missing_vertical_sync();
  a_field_start_found_off_is_put_right();
  a_new_rhythm_is_believed();
  levels_and_flywheel_together_and_apart();
  smooth_lines_stay_between_their_neighbours();
  smooth_lines_pixel_by_pixel();
  stripes_at_the_subcarrier_stay_brightness();
  flat_colours_come_out_as_sent();
  a_third_of_the_burst_keeps_the_colour();
  the_comb_comes_and_goes_while_decoding();
  the_pieces_do_not_show_in_the_picture();
  the_sync_path_four_samples_a_step();
  the_picture_gets_its_own_black_and_white();
  the_camera_range_only_widens();
  a_weak_signal_keeps_the_range_but_teaches_nothing();
  switched_off_and_on_again();
  the_colour_does_not_move_the_points();
  highlights_over_the_standard_white_are_kept();
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
