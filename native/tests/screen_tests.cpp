// kp_screen_tests: the screen's rules that need no GL (ctest: "screen"). Plain checks, as in radio_tests.cpp.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "latency.h"
#include "dvr_queue.h"
#include "handover.h"
#include "loop_test.h"
#include "shown_picture.h"

using namespace kp;

static int g_checks = 0, g_failed = 0;
#define CHECK(c)                                                                  \
  do {                                                                            \
    g_checks++;                                                                   \
    if (!(c)) {                                                                   \
      g_failed++;                                                                 \
      std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c);  \
    }                                                                             \
  } while (0)

static bool near(float a, double b) { return std::fabs(a - b) < 0.01; }

// Whole fields: a present each, the picture's top line taken a field before its bottom; the display shows each
// present 10 ms after it was handed over.
static void whole_fields() {
  LatencyMeter m;
  std::map<uint64_t, int64_t> shown;  // what the display says of each present
  const auto query = [&](uint64_t id) {
    const auto it = shown.find(id);
    return it == shown.end() ? LatencyMeter::kPending : it->second;
  };
  const double field = 1 / 59.94;
  for (int i = 1; i <= 60; i++) {
    const double t = 100 + i * field, bottom = t - 0.001, top = bottom - 0.015;
    // the compositor expects it up when it is
    m.presented({.t = t, .id = static_cast<uint64_t>(i), .expected = t + 0.010, .posted = t - 0.002},
                {top, bottom, {{top, 1.0f}}});
    m.poll(t, query);  // not shown yet
    shown[i] = static_cast<int64_t>(std::llround((t + 0.010) * 1e9));
  }
  m.poll(102, query);
  const LatencyStats s = m.take(102);
  CHECK(s.presents == 60 && s.shown == 60 && s.dropped == 0 && s.unknown == 0);
  CHECK(near(s.handed.top, 16.0) && near(s.handed.bottom, 1.0));
  CHECK(near(s.displayed.top, 26.0) && near(s.displayed.bottom, 11.0) && near(s.displayed.slow, 26.0));
  CHECK(near(s.expected.top, 26.0) && near(s.expected.bottom, 11.0) && near(s.render, 2.0));
  CHECK(near(s.handed.slow, 16.0) && near(s.expected.slow, 26.0) && near(s.to_screen, 1.0));
  // a new window
  const LatencyStats e = m.take(103);
  CHECK(e.presents == 0 && e.displayed.top == 0 && near(e.seconds, 1.0));
}

// Strips: three presents per refresh, of which the display shows only the last (the others replaced before it
// latched them). The top line came in the first present of a refresh: it went up with the third.
static void replaced_presents_go_up_with_the_next() {
  LatencyMeter m;
  std::map<uint64_t, int64_t> shown;
  const auto query = [&](uint64_t id) { return shown.count(id) ? shown[id] : LatencyMeter::kPending; };
  m.presented({.t = 10.000, .id = 1}, {.top_t = 9.998});  // the top strip, its top line taken 2 ms before
  m.presented({.t = 10.002, .id = 2}, {});
  m.presented({.t = 10.004, .id = 3}, {.bottom_t = 9.0035});  // ... and the bottom of an older picture
  shown[1] = LatencyMeter::kDropped;
  shown[2] = LatencyMeter::kDropped;
  m.poll(10.005, query);  // 3 still pending: 1 and 2 are counted as replaced, their lines wait for a present shown
  const LatencyStats w = m.take(10.005);
  CHECK(w.shown == 0 && w.dropped == 2 && w.displayed.top == 0);
  shown[3] = static_cast<int64_t>(10.012e9);
  m.poll(10.013, query);
  const LatencyStats s = m.take(10.013);
  CHECK(s.shown == 1 && s.dropped == 0);
  CHECK(near(s.displayed.top, 14.0));       // taken 9.998, up at 10.012
  CHECK(near(s.displayed.bottom, 1008.5));  // the bottom in present 3 itself
  // a present the display never says anything of is given up after a while, and the next one does not take its
  // lines
  m.presented({.t = 11.000, .id = 4}, {.top_t = 10.990});
  m.presented({.t = 11.002, .id = 5}, {});
  shown[5] = static_cast<int64_t>(11.010e9);
  m.poll(11.003, query);
  CHECK(m.take(11.003).shown == 0);
  m.poll(11.000 + LatencyMeter::kGiveUpS + 0.01, query);
  const LatencyStats g = m.take(12);
  CHECK(g.unknown == 1 && g.shown == 1 && g.displayed.top == 0);
  // a present with no id (the display gives no times) is counted, and never waited for
  m.presented({.t = 12.5}, {.top_t = 12.49, .bottom_t = 12.495});
  m.poll(12.5, query);
  const LatencyStats n = m.take(13);
  CHECK(n.presents == 1 && n.shown == 0 && near(n.handed.top, 10.0));
}

// Strips drawn 4 ms after their oldest line was taken, but for one in ten, 20 ms, and one in two hundred, 60 ms; the
// top strip is never one of them. The picture's ends know nothing of it. The parts do: what the slowest twentieth
// took longer than, in the window, and over the log's windows the hundredth and the worst too. The same where the display
// says itself when each present went up, 10 ms on, every third replaced by the next: its strips go up with that one.
static void strips_that_come_late_are_seen() {
  LatencyMeter m;
  std::vector<double> at;  // when each present was handed over: its number is its place here, from 1
  const auto window = [&](double t0) {
    for (int i = 0; i < 600; i++) {
      const double t = t0 + i / 600.0, late = i % 200 == 57 ? 0.060 : i % 10 == 7 ? 0.020 : 0.004;
      at.push_back(t);
      NewLines lines{.parts = {{t - late, 2.5f}, {0, 9.0f}}};  // (and a part whose lines have no time)
      if (i % 10 == 0) lines.top_t = t - 0.004;
      if (i % 10 == 9) lines.bottom_t = t - 0.003;
      m.presented({.t = t, .id = at.size(), .expected = t + 0.004}, lines);
    }
    m.poll(t0 + 1, [&](uint64_t id) {
      return id % 3 == 2 ? LatencyMeter::kDropped : std::llround((at[id - 1] + 0.010) * 1e9);
    });
    return m.take(t0 + 1, 120, true);
  };
  for (int second = 0; second < 3; second++) {
    const LatencyStats s = window(100 + second);
    CHECK(near(s.handed.top, 4) && near(s.handed.bottom, 3) && near(s.expected.top, 8) && near(s.to_screen, 2.5));
    CHECK(near(s.handed.slow, 20) && near(s.expected.slow, 24));
    CHECK(s.shown == 400 && s.dropped == 200 && s.displayed.top >= 14 && s.displayed.top < 16);
    CHECK(s.displayed.slow >= 30 && s.displayed.slow < 32);
  }
  const LatencyTail t = m.take_tail();
  CHECK(t.parts == 1800 && near(t.median, 4) && near(t.p95, 20) && near(t.p99, 20) && near(t.worst, 60));
  CHECK(m.take_tail().parts == 0 && m.take_tail().worst == 0);
  CHECK(latency_log({}, t).find("all 1800 parts since the last such line handed over: 4.0 ms (95% 20.0, 99% 20.0, "
                                "worst 60.0)") != std::string::npos);
}

// The window as the app reads it (the keys are RadioStatus.kt's PictureDelay), and as the log has it. Front-buffer
// drawing: two presents a second apart, each drawn 10 ms after its top line was taken and 6 ms after its bottom one,
// expected on the display 4 ms on; the display gives no times.
static void the_window_for_the_app_and_the_log() {
  LatencyMeter m;
  m.presented({.t = 5.010, .expected = 5.014}, {5.000, 5.004, {{5.000, 6.0f}}});
  m.presented({.t = 5.510, .expected = 5.514}, {5.500, 5.504, {{5.500, 6.0f}}});
  const LatencyStats s = m.take(6.010, 120, true);
  CHECK(s.refresh_hz == 120 && s.front && near(s.seconds, 1.0));
  const std::string json = latency_json(s);
  CHECK(json == "{\"presents_s\":2,\"shown_s\":0,\"queued_top_ms\":10.0,\"queued_bottom_ms\":6.0,"
                "\"queued_slow_ms\":10.0,\"shown_top_ms\":0.0,\"shown_bottom_ms\":0.0,\"shown_slow_ms\":0.0,"
                "\"expected_top_ms\":14.0,\"expected_bottom_ms\":10.0,\"expected_slow_ms\":14.0,"
                "\"refresh_hz\":120.0,\"front\":true}");
  if (g_failed) std::fprintf(stderr, "  %s\n", json.c_str());
  const std::string log = latency_log(s, {});
  CHECK(log.find("screen (front buffer: handed over = drawn on screen): 2 presents in 1.0 s") == 0);
  CHECK(log.find("display 120 Hz") != std::string::npos);
  CHECK(log.find("expected shown: top 14.0 ms, bottom 10.0 ms") != std::string::npos);
  // nothing in the window, the display not known: all noughts, and no front buffer
  const std::string none = latency_json(m.take(7));
  CHECK(none.find("\"presents_s\":0,") != std::string::npos);
  CHECK(none.find("\"refresh_hz\":0.0,\"front\":false}") != std::string::npos);
}

// The worker is given the very storage the decoder drew into, and the decoder a spare for the next: four pictures
// queued, a fifth dropped with the decoder's storage left where it was, then all four read in order.
static void dvr_queue_moves_pictures_and_drops_when_full() {
  DvrQueue q(1, 2);
  PictureBuffer picture = std::make_shared<std::vector<uint8_t>>(8, 0);
  const Frame f{picture->data(), 1, 2, 0, 2, {1, 2}};
  const uint8_t *first = picture->data();
  for (int i = 1; i <= 4; ++i) {
    const uint8_t *drawn = picture->data();
    (*picture)[0] = uint8_t(i);
    q.keep(f, picture);
    CHECK(picture->data() != drawn && picture->size() == 8 && q.waiting() == unsigned(i));
  }
  const auto *held = q.front();
  CHECK(held && held->rgbx->data() == first && (*held->rgbx)[0] == 1 && held->captured_ns == 2000000000);
  const uint8_t *drawn = picture->data();
  q.keep(f, picture);
  CHECK(q.dropped == 1 && picture->data() == drawn);
  for (int i = 1; i <= 4; ++i) {
    CHECK(q.front() && (*q.front()->rgbx)[0] == i);
    q.release();
  }
  CHECK(!q.front() && q.waiting() == 0);
  Frame other = f;
  other.height = 3;  // a picture of another shape (another standard's): the clip ends
  q.keep(other, picture);
  CHECK(q.changed && !q.front() && picture->data() == drawn);
}

// A strip's lines below its own are the picture before's: in data, or in rest once that picture was kept.
static void frame_rows_come_from_rest_below_the_strip() {
  std::vector<uint8_t> now(8, 0), before(8, 9);
  now[0] = 7;
  uint8_t whole[8]{};
  const Frame strip{now.data(), 1, 2, 0, 1, {}, before.data()};
  strip.copy_rows(whole, 0, 2);
  CHECK(whole[0] == 7 && whole[4] == 9);
  const Frame in_place{now.data(), 1, 2, 0, 1};
  in_place.copy_rows(whole, 0, 2);
  CHECK(whole[0] == 7 && whole[4] == 0);
}

// The input worker's sleep (DvrQueue::wait_for), with the reader on a thread of its own as on the phone: it runs
// its whole time when nothing comes, and a picture kept, a change of standard or wake() ends it. Each sleep here is
// five seconds long, so a reader that missed a wake would take five over a picture: the bounds are far from that,
// whatever the machine's load (and where it sleeps longer than told: 15 ms at the least on some Windows).
static void dvr_reader_sleeps_until_offered() {
  using std::chrono::milliseconds;
  using Clock = std::chrono::steady_clock;
  DvrQueue q(1, 2);
  PictureBuffer picture = std::make_shared<std::vector<uint8_t>>(8, 0);
  Frame f{picture->data(), 1, 2, 0, 2};
  auto t0 = Clock::now();
  q.wait_for(milliseconds(30));
  CHECK(Clock::now() - t0 >= milliseconds(30));

  std::atomic<int> got{0};
  std::atomic<bool> stop{false}, changed_seen{false};
  std::thread reader([&] {
    while (!stop.load()) {
      if (q.front()) {
        got++;
        q.release();
        continue;
      }
      if (q.changed.load(std::memory_order_acquire)) changed_seen = true;
      q.wait_for(std::chrono::seconds(5));
    }
  });
  t0 = Clock::now();
  for (int i = 0; i < 20; i++) {  // a picture every 5 ms, each taken before the next: none dropped
    std::this_thread::sleep_for(milliseconds(5));
    f.data = picture->data();
    q.keep(f, picture);
    for (int k = 0; k < 400 && got.load() <= i; k++) std::this_thread::sleep_for(milliseconds(1));
  }
  const auto pictures = Clock::now() - t0;
  CHECK(got.load() == 20 && q.dropped == 0);
  CHECK(pictures < milliseconds(4500));
  t0 = Clock::now();
  f.width = 2;  // another standard's picture
  q.keep(f, picture);
  for (int k = 0; k < 4500 && !changed_seen.load(); k++) std::this_thread::sleep_for(milliseconds(1));
  CHECK(changed_seen.load() && Clock::now() - t0 < milliseconds(4500));
  std::this_thread::sleep_for(milliseconds(10));  // the reader asleep again
  t0 = Clock::now();
  stop = true;
  q.wake();
  reader.join();
  CHECK(Clock::now() - t0 < milliseconds(4500));
}

// Whose lines the render thread finds in its texture when it looks, as strips come in between its looks, and which of
// them it copies for the DVR then: a finished picture's at once; the next one's only when a quarter of a picture came
// since its last look (it is behind); none that a later picture has come over, and none where lines are missing.
static void the_screen_knows_whose_lines_it_holds() {
  const auto is = [](const ShownLines &l, uint64_t id, int lo, int hi) { return l.id == id && l.lo == lo && l.hi == hi; };
  ShownRows r;
  CHECK(!r.post(4, 8, 8) && !r.take().count);  // begun in the middle of a picture
  CHECK(!r.post(0, 1, 8) && !r.take().count);  // too few lines to copy yet
  CHECK(!r.post(1, 2, 8) && !r.post(2, 3, 8));
  ShownCopies c = r.take();
  CHECK(c.count == 1 && c.lines[0].id && is(c.lines[0], c.lines[0].id, 0, 3) && !r.take().count);
  CHECK(!r.post(3, 4, 8) && !r.take().count);
  const uint64_t first = r.post(4, 8, 8);
  CHECK(first && first == c.lines[0].id);
  // the next picture's first strip before the look: the end of the first, then the start of the next, each its own
  CHECK(!r.post(0, 2, 8));
  c = r.take();
  CHECK(c.count == 2 && is(c.lines[0], first, 3, 8) && c.lines[1].id > first && is(c.lines[1], c.lines[1].id, 0, 2));
  const uint64_t second = c.lines[1].id;
  CHECK(!r.take().count);
  // the screen a whole picture behind: the one it never saw whole is not copied
  CHECK(!r.post(2, 6, 8) && r.post(6, 8, 8) == second);
  const uint64_t third = r.post(0, 8, 8);
  CHECK(third > second);
  c = r.take();
  CHECK(c.count == 1 && is(c.lines[0], third, 0, 8));
  // most of a picture behind: the lines of the finished one that the next came over are left out
  CHECK(!r.post(0, 1, 8) && !r.post(1, 3, 8));
  c = r.take();
  const uint64_t fourth = c.lines[0].id;
  CHECK(c.count == 1 && fourth > third && is(c.lines[0], fourth, 0, 3));
  CHECK(r.post(3, 8, 8) == fourth && !r.post(0, 5, 8));
  c = r.take();
  CHECK(c.count == 2 && is(c.lines[0], fourth, 5, 8) && is(c.lines[1], c.lines[1].id, 0, 5));
  r.post(6, 7, 8);  // a strip was lost
  CHECK(!r.take().count);
  r.post(0, 4, 8);  // a picture left unfinished, and the next one whole
  const uint64_t last = r.post(0, 8, 8);
  c = r.take();
  CHECK(c.count == 1 && is(c.lines[0], last, 0, 8));
  r.clear();
  const uint64_t fresh = r.post(0, 8, 8);
  CHECK(fresh > last && r.take().count == 1);
  // a screen that looks after every strip copies each picture once, whole
  for (int picture = 1; picture <= 3; picture++)
    for (int lo = 0; lo < 8; lo++) {
      const uint64_t id = r.post(lo, lo + 1, 8);
      c = r.take();
      if (lo < 7) CHECK(!id && !c.count);
      else CHECK(id == fresh + picture && c.count == 1 && is(c.lines[0], id, 0, 8));
    }
}

// A decoder's pictures, one pixel wide: row y of picture n is n * 1000 + y, the rows below a strip the picture
// before's (in the same storage, or with `kept` in that picture's own, as when the DVR keeps it: Frame::rest).
struct RowSource {
  RowSource(int height, bool kept_) : h(height), kept(kept_), now(static_cast<size_t>(height)), before(now) {}
  Frame strip(int lo, int hi) {
    if (lo == 0) {
      n++;
      if (kept) std::swap(now, before);
    }
    for (int y = lo; y < hi; y++) now[static_cast<size_t>(y)] = n * 1000 + y;
    const auto bytes = [](const std::vector<int32_t> &v) { return reinterpret_cast<const uint8_t *>(v.data()); };
    return {bytes(now), 1, h, lo, hi, {}, kept && hi < h ? bytes(before) : nullptr};
  }
  int h, n = 0;
  bool kept;
  std::vector<int32_t> now, before;
};
static std::vector<int32_t> rows_of(const TakenPicture &t) {
  std::vector<int32_t> v(t.rgbx.size() / 4);
  if (!v.empty()) std::memcpy(v.data(), t.rgbx.data(), t.rgbx.size());
  return v;
}
static int count(const ChangedRows &c) {
  return std::max(0, c.part[0].hi - c.part[0].lo) + std::max(0, c.part[1].hi - c.part[1].lo);
}

// A look that finds the last strip of one picture and the first of the next takes those two strips, not all that lies
// between them; one that comes after every strip takes the strip.
static void a_look_across_two_pictures_takes_two_strips() {
  constexpr int kH = 64, kStrip = 8;
  PictureHandover from;
  TakenPicture t;
  RowSource d(kH, false);
  const auto post = [&](int lo, double top = 0, double bottom = 0) {
    Frame f = d.strip(lo, lo + kStrip);
    f.times = {top, bottom};
    return from.post(f, 5.0);
  };
  post(0);
  from.take(t);
  CHECK(t.came.rows.all(kH) && t.height == kH && rows_of(t)[7] == 1007 && rows_of(t)[8] == 0);  // black below it
  for (int lo = kStrip; lo < kH - kStrip; lo += kStrip) {
    CHECK(!post(lo) && !from.came().whole);
    from.take(t);
    CHECK(count(t.came.rows) == kStrip && rows_of(t)[static_cast<size_t>(lo)] == 1000 + lo);
  }
  CHECK(post(kH - kStrip, 4.990, 4.991) == 1);
  CHECK(!post(0, 4.995, 4.996));
  from.take(t);
  CHECK(count(t.came.rows) == 2 * kStrip && t.copies.count == 2);
  CHECK(rows_of(t)[0] == 2000 && rows_of(t)[kStrip] == 1000 + kStrip && rows_of(t)[kH - 1] == 1000 + kH - 1);
  CHECK(t.came.lines.top_t == 4.995 && t.came.lines.bottom_t == 4.991 && t.came.posted_t == 5.0);
  const auto &parts = t.came.lines.parts;
  CHECK(parts.size() == 2 && parts[0].first_t == 4.990 && near(parts[0].to_screen_ms, 9) &&
        parts[1].first_t == 4.995 && near(parts[1].to_screen_ms, 4));
  from.take(t);
  CHECK(!t.came.rows.any() && t.came.lines.parts.empty() && rows_of(t)[0] == 2000);  // nothing came: the picture stays
  // strips that did not get here leave three stretches: all of it, as the decoder has it
  post(16), post(32), post(48);
  from.take(t);
  CHECK(t.came.rows.all(kH) && rows_of(t) == d.now);
}

// Strips of any height and whole pictures, looks at any moment, another shape, another channel: the picture taken is
// the one the decoder has sent, and the rows said to be new are those that came, no more.
static void the_picture_taken_is_the_one_sent() {
  std::mt19937 rng(7);
  const auto one_in = [&](unsigned n) { return rng() % n == 0; };
  const auto shape = [&] { return 16 + 8 * static_cast<int>(rng() % 4); };
  for (int run = 0; run < 200; run++) {
    PictureHandover from;
    TakenPicture t;
    RowSource d(shape(), run % 2 == 1);
    std::vector<int32_t> sent;  // what a screen shown every frame would have
    std::vector<char> came;     // its rows since the last look
    for (int step = 0, at = 0; step < 300; step++) {
      if (at == 0 && one_in(20)) d = RowSource(shape(), d.kept);
      if (one_in(60)) {  // another channel: the render thread lets the picture go at its next look
        from.clear();
        from.take(t);
        CHECK(!t.came.rows.any());
        t.rgbx.clear();
        sent.clear();
      }
      const int hi = at == 0 && one_in(12) ? d.h : std::min(d.h, at + 1 + static_cast<int>(rng() % 6));
      from.post(d.strip(at, hi), 1);
      if (static_cast<int>(sent.size()) != d.h) {
        sent.assign(d.now.size(), 0);
        came.assign(d.now.size(), 1);
      }
      std::copy(d.now.begin() + at, d.now.begin() + hi, sent.begin() + at);
      std::fill(came.begin() + at, came.begin() + hi, 1);
      at = hi % d.h;
      if (!one_in(3)) continue;
      from.take(t);
      CHECK(rows_of(t) == sent && t.height == d.h);
      CHECK(count(t.came.rows) == static_cast<int>(std::count(came.begin(), came.end(), 1)));
      for (const Rows &r : t.came.rows.part) CHECK(std::count(came.begin() + r.lo, came.begin() + r.hi, 0) == 0);
      std::fill(came.begin(), came.end(), 0);
    }
  }
}

// Trips out of a LoopTest's JSON (ms), and how many changes were forced.
static std::vector<float> loop_trips(LoopTest &lt, int *forced = nullptr) {
  const std::string js = lt.take_json();
  if (forced) *forced = std::atoi(js.c_str() + js.find("\"forced\":") + 9);
  std::vector<float> ms;
  for (const char *p = js.c_str() + js.find("\"ms\":[") + 6; *p && *p != ']';) {
    char *end;
    ms.push_back(std::strtof(p, &end));
    p = *end == ',' ? end + 1 : end;
  }
  return ms;
}

// The camera loop test run for `seconds` on a camera that scans a picture of kRows rows a field at a time (NTSC),
// handed to the screen in strips of kStripRows, a present after each: `cell(y, c, t, up)` is what the camera's row y,
// cell c shows as it is scanned at t, where up(t0) is whether the screen was white at t0. The trips of the first
// `settle` seconds are left out, as the app leaves them out.
constexpr int kLoopRows = 240, kLoopStripRows = 8;
constexpr double kLoopField = 1 / 59.94;
template <typename Cell>
static void run_loop(LoopTest &lt, double seconds, Cell cell, double settle = 0) {
  std::vector<std::pair<double, bool>> ups{{-1, lt.white()}};  // when each colour went up
  const auto up = [&](double t0) {
    bool w = ups.front().second;
    for (const auto &u : ups)
      if (u.first <= t0) w = u.second;
    return w;
  };
  std::vector<float> cells(kLoopStripRows * LoopTest::kCols);
  const double strip_s = kLoopField * kLoopStripRows / kLoopRows;
  for (long k = 1; k * strip_s < seconds; k++) {
    const double t = k * strip_s;
    if (settle > 0 && t >= settle) {
      lt.take_json();
      settle = 0;
    }
    const int y0 = static_cast<int>(k % (kLoopRows / kLoopStripRows)) * kLoopStripRows;
    for (int i = 0; i < kLoopStripRows; i++)
      for (int c = 0; c < LoopTest::kCols; c++) cells[i * LoopTest::kCols + c] = cell(y0 + i, c, t, up);
    lt.saw(cells.data(), y0, kLoopStripRows, t);
    lt.presented(t);
    if (lt.white() != ups.back().second) ups.push_back({t, lt.white()});
  }
}

// A camera that sees nothing but the screen, 30 ms late: every trip is 30 ms, and at most a strip more.
static void the_loop_is_timed_round_the_camera() {
  LoopTest lt;
  lt.start();
  run_loop(lt, 3, [](int y, int c, double t, auto up) {
    return (up(t - 0.030) ? 200.f : 40.f) + static_cast<float>((y + c) % 7);
  });
  int forced = -1;
  const std::vector<float> ms = loop_trips(lt, &forced);
  CHECK(forced == 1);  // the first change: nothing seen yet
  CHECK(ms.size() > 50);
  for (float m : ms) CHECK(m >= 29.9f && m <= 30.0f + kLoopField * 1e3 * kLoopStripRows / kLoopRows + 0.1f);
  CHECK(loop_trips(lt).empty());  // taken
}

// The phone in the middle of the camera's view, a fifth of its height and half its width, its lines 2 ms late; around
// it, something darker than the phone's black. Turned at once, the loop would keep in step with the scan; the random
// wait spreads the changes over it: the trips run from 2 ms to a field more, about evenly. And what is around the
// phone is never taken for its black.
static void the_loop_is_not_in_step_with_the_scan() {
  LoopTest lt;
  lt.start();
  run_loop(lt, 30, [](int y, int c, double t, auto up) {
    const bool phone = y >= kLoopRows * 2 / 5 && y < kLoopRows * 3 / 5 && c >= 4 && c < 12;
    return phone ? (up(t - 0.002) ? 200.f : 60.f) : 20.f + static_cast<float>(c % 3);
  }, 1);
  const std::vector<float> ms = loop_trips(lt);
  CHECK(ms.size() > 500);
  int thirds[3] = {};
  const double field_ms = kLoopField * 1e3;
  for (float m : ms) {
    CHECK(m >= 1.9f && m <= 2 + field_ms + 1);
    thirds[std::clamp(static_cast<int>((m - 2) / field_ms * 3), 0, 2)]++;
  }
  for (int n : thirds) CHECK(n > static_cast<int>(ms.size()) / 5);
}

// The camera's exposure follows the phone: as it turns white, what is around it darkens, and the other way round, as
// late as the phone's lines. Just after a change, what is around the phone shows the colour before, the wrong way
// round: as if it showed the one now up. Those cells count for nothing once learnt, and no trip is under 2 ms.
static void what_changes_the_wrong_way_round_is_not_the_phone() {
  LoopTest lt;
  lt.start();
  run_loop(lt, 30, [](int y, int c, double t, auto up) {
    const bool phone = y >= kLoopRows * 2 / 5 && y < kLoopRows * 3 / 5 && c >= 4 && c < 12;
    const bool w = up(t - 0.002);
    return phone ? (w ? 200.f : 60.f) : (w ? 70.f : 130.f);
  }, 3);
  const std::vector<float> ms = loop_trips(lt);
  CHECK(ms.size() > 500);
  int fast = 0;
  for (float m : ms) fast += m < 1.9f;
  CHECK(fast == 0);
}

// Nothing to see (the camera looks away, or at a screen with no contrast): the colour changes anyway, every half
// second, and none of those is a trip.
static void a_loop_not_seen_changes_anyway() {
  LoopTest lt;
  lt.start();
  bool was = lt.white();
  int changes = 0;
  const std::vector<float> cells(8 * LoopTest::kCols, 100.f);
  for (double t = 0; t < 2.05; t += 0.002) {
    lt.saw(cells.data(), 0, 8, t);
    lt.presented(t);
    if (lt.white() != was) {
      was = lt.white();
      changes++;
    }
  }
  CHECK(changes == 5);  // at once, then at 0.5, 1.0, 1.5 and 2.0 s
  int forced = -1;
  CHECK(loop_trips(lt, &forced).empty());
  CHECK(forced == 5);
}

// One strip 3 ms after each change shows the new colour (noise, a few cells taken for the phone's), the strips after it
// the colour before, until the camera shows the change 30 ms late: that strip is a candidate the next one does not
// bear out, and every trip is 30 ms (and at most a strip), as if it were not there.
static void a_strip_the_next_does_not_bear_out_ends_no_trip() {
  LoopTest lt;
  lt.start();
  const double strip_s = kLoopField * kLoopStripRows / kLoopRows;
  run_loop(lt, 5, [&](int y, int c, double t, auto up) {
    const bool noise = up(t - 0.003) != up(t - 0.003 - strip_s);  // the first strip 3 ms after a change
    return ((noise ? up(t - 0.003) : up(t - 0.030)) ? 200.f : 40.f) + static_cast<float>((y + c) % 7);
  });
  const std::vector<float> ms = loop_trips(lt);
  CHECK(ms.size() > 80);
  for (float m : ms) CHECK(m >= 29.9f && m <= 30.0f + strip_s * 1e3 + 0.1f);
}

// A "camera" that shows the screen's colour at once, in lines the screen has had for 5 ms (their times given): lines
// taken before a colour began to go up (1 ms before it went up) cannot show it, so no trip is under 4 ms.
static void lines_taken_before_the_colour_went_up_end_no_trip() {
  LoopTest lt;
  lt.start();
  std::vector<float> cells(kLoopStripRows * LoopTest::kCols);
  long n = 0;
  for (double t = 0; t < 3; t += 0.002, n++) {
    for (int i = 0; i < kLoopStripRows * LoopTest::kCols; i++)
      cells[i] = (lt.white() ? 200.f : 40.f) + static_cast<float>(i % 7);
    const int y0 = static_cast<int>(n % (kLoopRows / kLoopStripRows)) * kLoopStripRows;
    lt.saw(cells.data(), y0, kLoopStripRows, t, t - 0.005);
    lt.presented(t, t - 0.001);  // begun 1 ms before it went up
  }
  const std::vector<float> ms = loop_trips(lt);
  CHECK(ms.size() > 100);
  // lines from 1 ms before it went up on: 4 ms, then a look or so (but the first ones, as each row's cells learn their
  // colours: a row is looked at once in 30 looks here)
  for (size_t i = 0; i < ms.size(); i++) {
    CHECK(ms[i] >= 3.9f);
    if (i >= 20) CHECK(ms[i] <= 6.1f);
  }
}

int main() {
  a_look_across_two_pictures_takes_two_strips();
  the_picture_taken_is_the_one_sent();
  the_screen_knows_whose_lines_it_holds();
  dvr_queue_moves_pictures_and_drops_when_full();
  frame_rows_come_from_rest_below_the_strip();
  dvr_reader_sleeps_until_offered();
  whole_fields();
  replaced_presents_go_up_with_the_next();
  strips_that_come_late_are_seen();
  the_window_for_the_app_and_the_log();
  the_loop_is_timed_round_the_camera();
  the_loop_is_not_in_step_with_the_scan();
  what_changes_the_wrong_way_round_is_not_the_phone();
  a_loop_not_seen_changes_anyway();
  a_strip_the_next_does_not_bear_out_ends_no_trip();
  lines_taken_before_the_colour_went_up_end_no_trip();
  std::fprintf(stderr, "kp_screen_tests: %d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
