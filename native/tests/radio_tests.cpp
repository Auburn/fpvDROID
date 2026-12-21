// kp_radio_tests: the radio's rules that need no adapter (ctest: "radio"). Plain checks, no framework: each
// failed CHECK prints its line, and the program's exit status says whether any did.
//   kp_radio_tests --time   what the two-antenna combiner costs a sample, combining and in select mode (Best)
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "bank_holes.h"
#include "bank_order.h"
#include "bank_paths.h"
#include "blind_spot_repair.h"
#include "capture_pack.h"
#include "combine.h"
#include "decode_queue.h"
#include "decoder_helps.h"
#include "fallback_policy.h"
#include "frame_gate.h"
#include "gain_control.h"
#include "half.h"
#include "hdz_gain.h"
#include "iq_file.h"
#include "log.h"
#include "recording.h"
#include "steps.h"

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

using FP = FallbackPolicy;
static constexpr double k40 = 40e6, k20 = 20e6;
static constexpr FP::Stopped kWedged = FP::Stopped::Wedged, kFailing = FP::Stopped::StreamFailing;
// the busier processing thread's load at the polls: busy unless a test says otherwise
static constexpr double kBusy = 0.9, kIdle = 0.6;

// A watch from t0 to t1 with the receiver's count read whenever the policy asks: `total` at every poll, with the
// processing at `load`. True when a poll said to fall back.
static bool poll(FP &p, int64_t t0, int64_t t1, double fs, uint64_t total, double load = kBusy) {
  for (int64_t t = t0; t <= t1; t += 50)
    if (p.poll_due(t) && p.blocks_lost(t, fs, total, load)) return true;
  return false;
}

// ---------------------------------------------------------------------------------------- FallbackPolicy

static void fallback_restarts() {
  FP p;
  CHECK(!p.active() && p.rate_for(1) == 1 && p.rate_for(2) == 2);
  p.watch_started(1000);
  // any number of them inside the grace: a stream that starts badly is left alone
  for (int64_t t = 1000; t < 1000 + FP::kGraceMs; t += 300) CHECK(!p.stream_restarted(t, k40));
  CHECK(!p.active());
  // after it, the third within the window
  const int64_t g = 1000 + FP::kGraceMs;
  CHECK(!p.stream_restarted(g, k40));
  CHECK(!p.stream_restarted(g + 2000, k40));
  CHECK(p.stream_restarted(g + FP::kWindowMs, k40));  // the first is still (just) inside the window
  CHECK(p.active() && p.rate_for(1) == 2 && p.rate_for(2) == 2);
}

static void fallback_restarts_spread_out() {
  FP p;
  p.watch_started(0);
  // two in any window, for a minute: a stream that restarts now and then stays at 40 MS/s
  for (int64_t t = FP::kGraceMs; t < 60000; t += FP::kWindowMs / 2 + 1) CHECK(!p.stream_restarted(t, k40));
  CHECK(!p.active());
}

static void fallback_only_from_40() {
  FP p;
  p.watch_started(0);
  for (int64_t t = FP::kGraceMs; t < FP::kGraceMs + 3000; t += 100) CHECK(!p.stream_restarted(t, k20));
  CHECK(!poll(p, FP::kGraceMs + 3000, FP::kGraceMs + 6000, k20, 0));
  CHECK(!poll(p, FP::kGraceMs + 6050, FP::kGraceMs + 9000, k20, 500));
  CHECK(!p.active());
}

static void fallback_lost_blocks() {
  FP p;
  p.watch_started(0);
  // lost during the grace: not held against the stream, however many
  CHECK(!poll(p, 0, 5000, k40, 7));
  CHECK(!poll(p, 5050, FP::kGraceMs + 1000, k40, 7 + 400));
  // one short of the threshold after it: still not
  CHECK(!poll(p, FP::kGraceMs + 1050, FP::kGraceMs + 2000, k40, 407 + FP::kDrops - 1));
  CHECK(!p.active());
  // the one more
  CHECK(poll(p, FP::kGraceMs + 2050, FP::kGraceMs + 3000, k40, 407 + FP::kDrops));
  CHECK(p.active());
}

static void fallback_lost_blocks_slowly() {
  FP p;
  p.watch_started(0);
  // the threshold less one in every window, kept up: a host that stalls now and then stays at 40 MS/s
  uint64_t total = 0;
  for (int64_t t = FP::kGraceMs; t < 90000; t += FP::kWindowMs + FP::kPollMs + 50) {
    total += FP::kDrops - 1;
    CHECK(!poll(p, t, t + FP::kWindowMs + FP::kPollMs, k40, total));
  }
  CHECK(!p.active());
}

static void fallback_poll_cadence() {
  FP p;
  p.watch_started(100);
  CHECK(p.poll_due(100));  // the watch's first block gives the count to measure from
  CHECK(!p.poll_due(100 + FP::kPollMs - 1));
  CHECK(p.poll_due(100 + FP::kPollMs));
  CHECK(!p.poll_due(100 + FP::kPollMs + 1));
}

static void fallback_cleared() {
  FP p;
  p.watch_started(0);
  for (int i = 0; i < FP::kFaults; i++) p.stream_restarted(FP::kGraceMs + i, k40);
  CHECK(p.active());
  // Radio::open(): 40 MS/s is tried again ...
  p.adapter_opened();
  CHECK(!p.active() && !p.disabled() && p.rate_for(1) == 1);
  // ... and so it is after a changed Radio::set_watch_rate()
  FP r;
  r.watch_started(0);
  for (int i = 0; i < FP::kFaults; i++) r.stream_restarted(FP::kGraceMs + i, k40);
  CHECK(r.active());
  r.watch_rate_set();
  CHECK(!r.active() && !r.disabled() && r.rate_for(1) == 1);
  // ... and can fall back again
  p.watch_started(100000);
  bool fell = false;
  for (int i = 0; i < FP::kFaults; i++) fell = p.stream_restarted(100000 + FP::kGraceMs + i, k40);
  CHECK(fell && p.active());
}

static void fallback_disabled_by_a_wedge_at_20() {
  FP p;
  p.watch_started(0);
  // a wedge at 40 MS/s, or outside a watch, says nothing about 20 MS/s
  p.receiver_stopped(kWedged, true, k40);
  CHECK(!p.disabled() && !p.active());
  for (int i = 0; i < FP::kFaults; i++) p.stream_restarted(FP::kGraceMs + i, k40);
  CHECK(p.active());
  p.receiver_stopped(kWedged, false, k20);
  CHECK(!p.disabled());
  // nor does a stop of another kind (the adapter lost, a retune that kept failing)
  p.receiver_stopped(FP::Stopped::Other, true, k20);
  CHECK(!p.disabled() && p.active());
  // fallen back, watching, wedged: 20 MS/s is the worse of the two here
  p.receiver_stopped(kWedged, true, k20);
  CHECK(p.disabled() && p.active());
  // the reopen clears the fallback and keeps the lesson: no evidence of either kind counts from now on
  p.adapter_opened();
  CHECK(p.disabled() && !p.active() && p.rate_for(1) == 1);
  p.watch_started(100000);
  const int64_t g = 100000 + FP::kGraceMs;
  for (int64_t t = g; t < g + 2000; t += 50) CHECK(!p.stream_restarted(t, k40));
  CHECK(!poll(p, g + 2000, g + 3000, k40, 0));
  CHECK(!poll(p, g + 3050, g + 6000, k40, 1000));
  CHECK(!p.active());
}

static void fallback_when_40_never_streams() {
  FP p;
  p.watch_started(0);
  // the receiver gives up at 20 MS/s, or outside a watch, or for another reason: that says nothing about 40 MS/s
  p.receiver_stopped(kFailing, true, k20);
  p.receiver_stopped(kFailing, false, k40);
  p.receiver_stopped(FP::Stopped::Other, true, k40);
  CHECK(!p.active());
  // in a 40 MS/s watch it falls back at once, inside the grace
  p.receiver_stopped(kFailing, true, k40);
  CHECK(p.active() && p.rate_for(1) == 2);
  // the reopen that follows keeps it, and so does the next
  p.adapter_opened();
  CHECK(p.active() && p.rate_for(1) == 2);
  p.watch_started(5000);
  p.adapter_opened();
  CHECK(p.active() && p.rate_for(1) == 2);
  // a wedge at 20 MS/s then does not end the falling back: 20 MS/s is all this host has
  p.watch_started(9000);
  p.receiver_stopped(kWedged, true, k20);
  CHECK(!p.disabled() && p.active());
  // the watch rate set anew tries 40 MS/s again, and the next reopen does not bring the fallback back
  p.watch_rate_set();
  CHECK(!p.active() && p.rate_for(1) == 1);
  p.adapter_opened();
  CHECK(!p.active() && p.rate_for(1) == 1);
  // ... and it can fall back the same way again
  p.watch_started(20000);
  p.receiver_stopped(kFailing, true, k40);
  CHECK(p.active());
}

static void fallback_not_held_after_giving_up() {
  FP p;
  p.watch_started(0);
  for (int i = 0; i < FP::kFaults; i++) p.stream_restarted(FP::kGraceMs + i, k40);
  p.receiver_stopped(kWedged, true, k20);  // fallen back by restarts, then wedged at 20 MS/s: no more falling back
  CHECK(p.disabled());
  p.adapter_opened();
  p.watch_started(100000);
  p.receiver_stopped(kFailing, true, k40);
  CHECK(!p.active() && p.rate_for(1) == 1);
  // a fallback already running is not made to hold over reopens either
  FP q;
  q.watch_started(0);
  for (int i = 0; i < FP::kFaults; i++) q.stream_restarted(FP::kGraceMs + i, k40);
  q.receiver_stopped(kFailing, true, k40);
  CHECK(q.active());
  q.adapter_opened();
  CHECK(!q.active());
}

// A watch that may not fall back (HDZero's): restarts, lost blocks and a receiver that gives up, past the grace, take
// it to 20 MS/s no more than they do a later watch; its lost blocks while busy count for late_busy as any watch's.
static void no_fallback_for_a_watch_that_may_not() {
  FP p;
  p.watch_started(0, /*may_fall_back=*/false);
  const int64_t g = FP::kGraceMs;
  for (int64_t t = g; t < g + 2000; t += 100) CHECK(!p.stream_restarted(t, k40));
  CHECK(!poll(p, 0, g + 2000, k40, 0));
  CHECK(!poll(p, g + 2050, g + 4000, k40, 500));
  p.receiver_stopped(kFailing, true, k40);
  p.receiver_stopped(kWedged, true, k40);
  CHECK(!p.active() && !p.disabled() && p.rate_for(1) == 1);
  CHECK(p.late_busy(g + 4000) == 500);
  p.adapter_opened();
  CHECK(!p.active() && p.rate_for(1) == 1);
  // the next watch, one that may, falls back as ever: on the receiver giving up, and on evidence after its grace
  p.watch_started(100000);
  p.receiver_stopped(kFailing, true, k40);
  CHECK(p.active());
  p.watch_rate_set();
  p.watch_started(200000);
  CHECK(!poll(p, 200000, 200000 + g + 500, k40, 500));
  CHECK(poll(p, 200000 + g + 550, 200000 + g + 1500, k40, 500 + FP::kDrops));
  CHECK(p.active());
}

static void late_busy_counts_the_current_watch() {
  FP p;
  CHECK(p.late_busy(0) == 0);  // no watch
  // what the count stood at before the watch (a scan, a stream test, an earlier watch) is not this watch's
  p.watch_started(1000);
  CHECK(!poll(p, 1000, 2000, k20, 50));
  CHECK(p.late_busy(2000) == 0);
  // at any rate, and inside the grace: three more
  CHECK(!poll(p, 2050, 3000, k20, 53));
  CHECK(p.late_busy(3000) == 3);
  // they stay for the window, then go
  CHECK(!poll(p, 3050, 2000 + FP::kWindowMs, k20, 53));
  CHECK(p.late_busy(2000 + FP::kWindowMs) == 3);
  CHECK(!poll(p, 2050 + FP::kWindowMs, 3000 + FP::kWindowMs, k20, 53));
  CHECK(p.late_busy(3000 + FP::kWindowMs) == 0);
  // another mode: nothing
  CHECK(!poll(p, 3050 + FP::kWindowMs, 20000, k20, 53));
  CHECK(!poll(p, 20050, 21000, k20, 60));
  CHECK(p.late_busy(21000) == 7);
  p.watch_ended();
  CHECK(p.late_busy(21000) == 0);
  // the next watch starts from the count as it then stands
  p.watch_started(30000);
  CHECK(!poll(p, 30000, 31000, k40, 90));
  CHECK(p.late_busy(31000) == 0);
  CHECK(!poll(p, 31050, 32000, k40, 91));
  CHECK(p.late_busy(32000) == 1);
}

// One poll at t: the receiver's count stands at `total`, the processing busy.
static void count_at(FP &p, int64_t t, uint64_t total) {
  CHECK(p.poll_due(t));
  CHECK(!p.blocks_lost(t, k40, total, kBusy));
}

static void late_busy_leaves_out_a_streams_first_moments() {
  FP p;
  p.watch_started(0);
  // the stream's first block comes 100 ms into the watch; 11 ms later it loses four (a Pixel 8 Pro, every start)
  count_at(p, 100, 20);
  CHECK(p.late_busy(100) == 0);
  count_at(p, 300, 24);
  CHECK(p.late_busy(300) == 0);
  // settled: counted from here
  count_at(p, 500, 24);
  CHECK(p.late_busy(500) == 0);
  count_at(p, 700, 25);
  CHECK(p.late_busy(700) == 1);
  count_at(p, 900, 27);
  CHECK(p.late_busy(900) == 3);
  // long after, the start no longer matters: only the window does
  for (int64_t t = 1100; t <= 20000; t += FP::kPollMs) count_at(p, t, 27);
  CHECK(p.late_busy(20000) == 0);
  count_at(p, 20200, 30);
  CHECK(p.late_busy(20200) == 3);
  // and the same at the start of the next watch
  p.watch_ended();
  p.watch_started(30000);
  count_at(p, 30050, 30);
  count_at(p, 30250, 34);
  CHECK(p.late_busy(30250) == 0);
  count_at(p, 30450, 34);
  count_at(p, 30650, 35);
  CHECK(p.late_busy(30650) == 1);
}

static void late_busy_goes_when_the_stream_stops() {
  FP p;
  p.watch_started(0);
  CHECK(!poll(p, 0, 1000, k40, 0));
  CHECK(!poll(p, 1050, 2000, k40, 4));
  CHECK(p.late_busy(2000) == 4);
  // no more blocks, so no more polls: the last count ages out by the clock alone
  CHECK(p.late_busy(1000 + FP::kWindowMs) == 4);
  CHECK(p.late_busy(2100 + FP::kWindowMs) == 0);
  CHECK(p.late_busy(60000) == 0);
}

static void late_busy_starts_over_at_a_fallback() {
  FP p;
  p.watch_started(0);
  CHECK(!poll(p, 0, FP::kGraceMs + 500, k40, 0));
  CHECK(poll(p, FP::kGraceMs + 550, FP::kGraceMs + 1500, k40, FP::kDrops));
  CHECK(p.active());
  // the 20 MS/s stream is measured from its own first block
  const int64_t t = FP::kGraceMs + 2000;
  CHECK(p.late_busy(t) == 0);
  CHECK(!poll(p, t, t + 1000, k20, FP::kDrops + 5));
  CHECK(p.late_busy(t + 1000) == 0);
  CHECK(!poll(p, t + 1050, t + 2000, k20, FP::kDrops + 7));
  CHECK(p.late_busy(t + 2000) == 2);
}

static void late_busy_leaves_out_what_the_link_lost_by_itself() {
  FP p;
  p.watch_started(0);
  CHECK(!poll(p, 0, 1000, k20, 0));
  // the adapter's link stalls with the processing half idle: 38 lost at one go, none of them the host's doing
  CHECK(!poll(p, 1050, 2000, k20, 38, kIdle));
  CHECK(p.late_busy(2000) == 0);
  // the processing busy from here on: what was lost before still does not count, what is lost now does
  CHECK(!poll(p, 2050, 3000, k20, 38));
  CHECK(p.late_busy(3000) == 0);
  CHECK(!poll(p, 3050, 4000, k20, 41));
  CHECK(p.late_busy(4000) == 3);
  // exactly at the line is not busy
  CHECK(!poll(p, 4050, 5000, k20, 45, FP::kBusyLoad));
  CHECK(p.late_busy(5000) == 3);
  // the fallback from 40 MS/s goes by every block lost, busy or not
  FP q;
  q.watch_started(0);
  CHECK(!poll(q, 0, FP::kGraceMs + 500, k40, 0, kIdle));
  CHECK(poll(q, FP::kGraceMs + 550, FP::kGraceMs + 1500, k40, FP::kDrops, kIdle));
}

// ---------------------------------------------------------------------------------------- FrameGate

static void gate_hides_the_frames_after_a_gap() {
  int shown = 0;
  FrameGate g([&](const Frame &) { shown++; });
  const FrameSink in = g.sink();
  const Frame f{nullptr, 0, 0, 0, 0};
  in(f);
  in(f);
  CHECK(shown == 2 && g.hidden() == 0);
  g.gap(1000);
  for (int i = 0; i < FrameGate::kFrames; i++) in(f);
  CHECK(shown == 2 && g.hidden() == FrameGate::kFrames);
  in(f);
  CHECK(shown == 3);
}

static void gate_hides_at_most_so_often() {
  int shown = 0;
  FrameGate g([&](const Frame &) { shown++; });
  const Frame f{nullptr, 0, 0, 0, 0};
  g.gap(1000);
  g.frame(f);
  // more gaps close behind: the frames already marked go, no new ones are
  g.gap(1100);
  g.gap(1000 + FrameGate::kEveryMs - 1);
  g.frame(f);
  g.frame(f);
  CHECK(shown == 1 && g.hidden() == FrameGate::kFrames);
  g.gap(1000 + FrameGate::kEveryMs);
  g.frame(f);
  CHECK(shown == 1 && g.hidden() == FrameGate::kFrames + 1);
}

static void gate_switched_off_and_reset() {
  int shown = 0;
  FrameGate g([&](const Frame &) { shown++; });
  const Frame f{nullptr, 0, 0, 0, 0};
  g.set_enabled(false);
  g.gap(1000);
  g.frame(f);
  CHECK(shown == 1 && g.hidden() == 0);
  g.set_enabled(true);
  g.gap(2000);
  g.frame(f);
  CHECK(shown == 1 && g.hidden() == 1);
  // a radio opened anew: the frame still marked is shown, the count starts over
  g.reset();
  g.frame(f);
  CHECK(shown == 2 && g.hidden() == 0);
}

// A picture that comes in strips (low latency) is hidden from the gap on: the strips before the gap were shown, the
// rest of that picture's and all of the next one's go nowhere, and the pictures count as hidden when they finish.
static void gate_hides_the_strips_of_hidden_frames() {
  int strips = 0, finished = 0;
  FrameGate g([&](const Frame &f) { (f.finished() ? finished : strips)++; });
  const FrameSink in = g.sink();
  const Frame top{nullptr, 720, 480, 0, 64}, bottom{nullptr, 720, 480, 448, 480};
  in(top);
  g.gap(1000);  // in the middle of a picture
  in(top);
  in(bottom);
  CHECK(g.hidden() == 1);
  in(top);
  in(top);
  in(bottom);
  CHECK(strips == 1 && finished == 0 && g.hidden() == FrameGate::kFrames);
  in(top);
  in(bottom);
  CHECK(strips == 2 && finished == 1);
}

// The keeper (the DVR) is offered the pictures shown, and only those: a hidden one is not the clip's either. With no
// keeper given the decoders are given none.
static void gate_offers_the_keeper_only_pictures_shown() {
  int kept = 0;
  FrameGate none([](const Frame &) {});
  CHECK(!none.keeper());
  FrameGate g([](const Frame &) {}, [&](const Frame &, PictureBuffer &) { kept++; });
  const FrameSink in = g.sink();
  const PictureKeeper keep = g.keeper();
  const Frame f{nullptr, 720, 480, 0, 480};
  PictureBuffer b;
  in(f);
  keep(f, b);
  CHECK(kept == 1);
  g.gap(1000);
  for (int i = 0; i < FrameGate::kFrames; i++) {
    in(f);
    keep(f, b);
  }
  CHECK(kept == 1 && g.hidden() == FrameGate::kFrames);
  in(f);
  keep(f, b);
  CHECK(kept == 2);
}

// ---------------------------------------------------------------------------------------- DecodeQueue

static DemodBlock block(DecodeQueue &q, float tag, bool gap = false) {
  DemodBlock b = q.blank();
  b.d.assign(4, tag);
  b.gap = gap;
  return b;
}

static void queue_in_order() {
  DecodeQueue q;
  const std::atomic<bool> stop{false};
  DemodBlock b;
  CHECK(!q.pop(b, 1, stop));
  q.push(block(q, 1));
  q.push(block(q, 2, true));
  CHECK(q.pop(b, 1, stop) && b.d[0] == 1 && !b.gap);
  CHECK(q.pop(b, 1, stop) && b.d[0] == 2 && b.gap);
  CHECK(!q.pop(b, 1, stop) && q.dropped() == 0);
}

static void queue_full_loses_the_oldest_and_keeps_its_gap() {
  DecodeQueue q;
  const std::atomic<bool> stop{false};
  q.push(block(q, 0, true));  // the stream had a hole before this one
  for (size_t i = 1; i <= DecodeQueue::kCap; i++) q.push(block(q, static_cast<float>(i)));
  CHECK(q.dropped() == 1);
  DemodBlock b;
  // block 0 went; the hole it marked is now marked on block 1
  CHECK(q.pop(b, 1, stop) && b.d[0] == 1 && b.gap);
  CHECK(q.pop(b, 1, stop) && b.d[0] == 2 && !b.gap);
  // lost blocks without a gap mark nothing on the next (two places were free: the rest of these each lose one)
  for (size_t i = 0; i < DecodeQueue::kCap; i++) q.push(block(q, 100));
  CHECK(q.dropped() == 1 + DecodeQueue::kCap - 2);
  CHECK(q.pop(b, 1, stop) && !b.gap);
  q.reset_dropped();
  CHECK(q.dropped() == 0);
  q.clear();
  CHECK(!q.pop(b, 1, stop));
}

// A lost block's samples, and those lost before it, are lost before the block after it, for its decoder to run on
// over (FrontEnd::lost); not when that block is for another decoder.
static void queue_full_carries_the_lost_samples_on() {
  const auto a = std::make_shared<FrontEnd>(20e6, 0, FrameSink{}), b = std::make_shared<FrontEnd>(20e6, 0, FrameSink{});
  const std::atomic<bool> stop{false};
  DemodBlock got;
  for (const bool same : {true, false}) {
    DecodeQueue q;
    DemodBlock first = block(q, 0);
    first.fe = a;
    first.lost = 7;  // (a bank lost before it)
    q.push(std::move(first));
    for (size_t i = 1; i <= DecodeQueue::kCap; i++) {
      DemodBlock next = block(q, static_cast<float>(i));
      next.fe = same ? a : b;
      q.push(std::move(next));
    }
    CHECK(q.dropped() == 1);
    CHECK(q.pop(got, 1, stop) && got.d[0] == 1 && got.lost == (same ? 7u + 4u : 0u) && !got.gap);
    CHECK(q.pop(got, 1, stop) && got.lost == 0);
  }
}

static void queue_buffers_go_round() {
  DecodeQueue q;
  const std::atomic<bool> stop{false};
  DemodBlock b = q.blank();
  b.d.reserve(5000);
  q.push(std::move(b));
  DemodBlock got;
  CHECK(q.pop(got, 1, stop));
  q.recycle(std::move(got));
  // the buffer comes back, with the room it had
  const DemodBlock again = q.blank();
  CHECK(again.d.capacity() >= 5000 && !again.fe && !again.gap);
  CHECK(q.blank().d.capacity() == 0);
}

static void queue_pop_gives_up_when_told_to_stop() {
  DecodeQueue q;
  const std::atomic<bool> stop{true};
  DemodBlock b;
  CHECK(!q.pop(b, 10000, stop));  // at once, not after the 10 s
}

// try_push() into a full queue loses the newest: it is left with the caller, buffer and all. With no room at all,
// nothing goes in.
static void queue_try_push_leaves_the_newest_out() {
  ThreadQueue<std::vector<int>> q(1);
  std::vector<int> a{1}, b{2, 3};
  CHECK(q.try_push(a) && a.empty());
  CHECK(!q.try_push(b) && b.size() == 2 && q.size() == 1);
  const std::atomic<bool> stop{false};
  std::vector<int> got;
  CHECK(q.pop(got, 1, stop) && got == std::vector<int>{1});
  CHECK(q.try_push(b) && q.size() == 1);
  ThreadQueue<int> none(0);
  int v = 5;
  CHECK(!none.try_push(v) && none.size() == 0);
}

// --------------------------------------------------------------------------------------------- HdzGain
// HDZero's gain follows the level: still inside kLow..kHigh; outside, towards kTarget in whole dB, at most kUp up and
// kDown down; within the receiver's range, and no higher than kTop. (Which stretches it is given is GainControl's:
// gain_of_an_hdzero_watch.)
static void hdz_gain_follows_the_level() {
  HdzGain g(49);
  CHECK(g.gain() == HdzGain::kStart);
  CHECK(g.update(150) == 12 && g.update(90) == 12 && g.update(250) == 12);
  CHECK(g.update(10) == 18);    // 23.5 dB too weak: kUp at most
  CHECK(g.update(10) == 24);
  CHECK(g.update(1250) == 6);   // overloaded: kDown at most
  CHECK(g.update(270) == 1);    // just over kHigh: towards kTarget, 5.1 dB rounded
  for (int i = 0; i < 20; i++) g.update(3);
  CHECK(g.gain() == HdzGain::kTop);  // an empty channel: kTop, not the receiver's 49
  CHECK(g.update(1250) == 18);       // a strong signal back: one change down, not three
  HdzGain top(30);
  for (int i = 0; i < 20; i++) top.update(5);
  CHECK(top.gain() == 30);     // no more than the receiver has
  for (int i = 0; i < 20; i++) top.update(2000);
  CHECK(top.gain() == 0);
  CHECK(HdzGain(8).gain() == 8);  // a receiver with less than kStart starts at its top
}

// --------------------------------------------------------------------------------------------- GainControl
using GC = GainControl;

// A bank of the HDZero watch as the radio gives it to the gain: a quarter of HdzGain::kStretchS of samples at the
// level rms on antenna A, stamped by the chip with the gain db as wifi-sdr does (its 0.95 dB steps; < 0: none), of
// stream gen. True: the app's pick has changed.
static bool hdz_bank(GC &g, double rms, double db, uint32_t gen = 1) {
  const size_t quarter = static_cast<size_t>(std::ceil(HdzGain::kStretchS * 40e6 / 4));
  const double stamp = db < 0 ? -1 : std::lround(db / 0.95) * 0.95;
  return g.hdz_bank({40e6, 0, stamp, gen}, {rms * rms * static_cast<double>(quarter) / HdzLevel::kStride, 0, quarter});
}
// A bank for each of dbs; a whole stretch of them at db.
static bool hdz_banks(GC &g, double rms, std::initializer_list<double> dbs, uint32_t gen = 1) {
  bool changed = false;
  for (const double db : dbs) changed = hdz_bank(g, rms, db, gen) || changed;
  return changed;
}
static bool hdz_stretch(GC &g, double rms, double db, uint32_t gen = 1) {
  return hdz_banks(g, rms, {db, db, db, db}, gen);
}

// An HDZero watch: the app's pick is HdzGain's, which follows the level of a stretch summed of the banks the chip
// took at the pick alone (their stamps), as an analog reading is: not those taken before a change, nor while a write
// is held up or under way, nor any of a stream never stamped, nor the hand's gain after a switch back to Auto. By
// hand, or with the chip's own gain control, the level moves nothing and the stretch starts again; the next analog
// watch has its own pick again, with what it knew of its carrier.
static void gain_of_an_hdzero_watch() {
  GC g;
  g.watch_started(5769e6);
  CHECK(g.for_tune(true).db == AnalogGain::kTop);
  g.hdz_watch_started(49);
  CHECK(g.for_tune(true).db == HdzGain::kStart && g.asked_db() == HdzGain::kStart && !g.for_tune(true).chip);
  CHECK(!hdz_stretch(g, 150, 12));                              // in range: no change
  CHECK(!hdz_banks(g, 10, {12, 12, 12}));                       // too weak, but not a stretch yet
  CHECK(hdz_bank(g, 10, 12) && g.for_tune(true).db == 18);      // the stretch's last bank: up (HdzGain::kUp at most)
  CHECK(!hdz_banks(g, 10, {12, 12, -1}));                       // banks queued before the write, none during it
  CHECK(!hdz_banks(g, 10, {18, 18, 18}));                       // the new gain's: a stretch from the first of them
  CHECK(hdz_bank(g, 10, 18) && g.for_tune(true).db == 24);
  for (int k = 0; k < 3; k++) CHECK(!hdz_stretch(g, 10, 18));   // a write held up three stretches: none of it read
  CHECK(!hdz_banks(g, 10, {-1, -1, 24, 24, 24}) && g.picked_db() == 24);  // none while under way: the gain before
  CHECK(hdz_bank(g, 10, 24) && g.for_tune(true).db == 30);
  CHECK(!hdz_stretch(g, 10, -1, 2) && !hdz_stretch(g, 10, -1, 2) && g.picked_db() == 30);  // a stream not stamped
  CHECK(g.for_tune(false).db == GC::kScan);                     // a scan step: not the watch's pick
  CHECK(!hdz_banks(g, 10, {30, 30}, 3));                        // half a stretch, then the gain by hand:
  g.set_by_hand(40);
  CHECK(!hdz_stretch(g, 10, 40, 3) && g.for_tune(true).db == 40);  // held, and the pick stays where it was
  g.set_by_hand(-1);
  CHECK(g.for_tune(true).db == 30);
  CHECK(!hdz_banks(g, 10, {40, 40, 30, 30}, 3));                // the hand's gain not read, nor the half from before
  CHECK(hdz_banks(g, 10, {30, 30}, 3) && g.for_tune(true).db == 36);
  g.set_enabled(false);                                         // the chip's own gain control (KP_APP_GAIN=0)
  CHECK(!hdz_stretch(g, 10, -1, 4) && g.for_tune(true).chip && g.picked_db() == 36);
  g.set_enabled(true);
  CHECK(!hdz_stretch(g, 10, 36, 5) && g.picked_db() == HdzGain::kTop);  // the app's again: at kTop, it stays there
  CHECK(hdz_stretch(g, 1250, 36, 5) && g.for_tune(true).db == 18);       // and moves on from there
  g.hdz_watch_started(49);                                      // each HDZero watch starts at kStart
  CHECK(g.for_tune(true).db == HdzGain::kStart && hdz_stretch(g, 10, 12, 6) && g.picked_db() == 18);
  g.watch_started(5769e6);                                      // analog again
  CHECK(g.for_tune(true).db == AnalogGain::kTop && !hdz_stretch(g, 10, 30, 7) && g.picked_db() == AnalogGain::kTop);
}

// The level as HdzLevel sums it, bank by bank: each antenna's rms over a stretch of kStretchS of samples, the stronger
// one's for the gain; nothing before the stretch is whole, and the next begins after it. A bank's sums as look() makes
// them of the samples (every kStride-th, in 12-bit units) read back as their rms.
static void hdz_level_sums_a_stretch() {
  HdzLevel lv;
  const size_t bank = 8192, banks = static_cast<size_t>(std::ceil(HdzGain::kStretchS * 40e6 / bank));
  const double looked = static_cast<double>(bank) / HdzLevel::kStride;
  for (size_t k = 0; k + 1 < banks; k++) {
    lv.add({100.0 * 100 * looked, 200.0 * 200 * looked, bank});
    CHECK(!lv.stretch(40e6));
  }
  lv.add({100.0 * 100 * looked, 200.0 * 200 * looked, bank});
  const std::optional<HdzLevel::Read> r = lv.stretch(40e6);
  CHECK(r && std::fabs(r->a - 100) < 1e-9 && std::fabs(r->b - 200) < 1e-9 && r->rms() == r->b);
  lv.add({1, 0, bank});
  CHECK(!lv.stretch(40e6));
  // A: I 60, Q 80 (rms 100) on the samples looked at, 0 between them; B: I and Q -1600 (rms 1600 x sqrt 2)
  std::vector<int16_t> a(2 * bank, 0), b(2 * bank, -1600 * 16);
  for (size_t i = 0; i < bank; i += HdzLevel::kStride) a[2 * i] = 60 * 16, a[2 * i + 1] = 80 * 16;
  const HdzLevel::Looked alone = HdzLevel::look(a.data(), nullptr, bank);
  CHECK(alone.samples == bank && alone.power_a > 0 && alone.power_b == 0);
  HdzLevel by_look;
  for (size_t k = 0; k < banks; k++) by_look.add(HdzLevel::look(a.data(), b.data(), bank));
  const std::optional<HdzLevel::Read> rl = by_look.stretch(40e6);
  CHECK(rl && std::fabs(rl->a - 100) < 1e-9 && std::fabs(rl->b - 1600 * std::sqrt(2.0)) < 1e-6);
}

// ----------------------------------------------------------------------------------------- Recording

// A folder of its own for a test's files, removed with everything in it at the end.
struct TempDir {
  std::filesystem::path p;
  TempDir() : p(std::filesystem::temp_directory_path() / ("kp_radio_tests_" + std::to_string(std::random_device{}()))) {
    std::filesystem::create_directories(p);
  }
  ~TempDir() {
    std::error_code e;
    std::filesystem::remove_all(p, e);
  }
  std::string operator/(const char *name) const { return (p / name).string(); }
};

// -1: no such file
static long long file_size(const std::string &path) {
  std::error_code e;
  const auto n = std::filesystem::file_size(path, e);
  return e ? -1 : static_cast<long long>(n);
}

static std::string file_text(const std::string &path) {
  std::ifstream f(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(f), {});
}

static constexpr size_t kRecBank = 4096;  // samples in a bank, as the 8822B's stream gives them

// A bank's words as the stream gives them: path A's I and Q at instant i (i % 1000, -(i % 1000)), path B's (-3, 5),
// and in some words a bit above the four samples' set (the recording clears it).
struct RecWords {
  std::vector<uint64_t> w;
  RecWords() : w(kRecBank) {
    for (size_t i = 0; i < kRecBank; i++) {
      const int k = static_cast<int>(i % 1000);
      const int16_t a[2] = {static_cast<int16_t>(k * 16), static_cast<int16_t>(-k * 16)}, b[2] = {-48, 80};
      w[i] = la_word(a, b) | (i % 7 == 0 ? uint64_t(1) << 53 : 0);
    }
  }
  const uint8_t *data() const { return reinterpret_cast<const uint8_t *>(w.data()); }
};

// Path `path` (0: A, 1: B) of PREFIX.pk48 as the tools read it (iq_file.h, by its .json): every pair.
static std::vector<int16_t> rec_path(const std::string &pre, int path) {
  IqFile f;
  if (!f.open(pre + (path ? "_b.pk48" : ".pk48"))) return {};
  std::vector<int16_t> v(2 * f.pairs());
  v.resize(2 * f.read(v.data(), f.pairs()));
  return v;
}

// The recording `pre` written out (its writer done: the app's wait, by progress()). False: not within 10 s.
static bool rec_ended(Recording &r, const std::string &pre) {
  for (int i = 0; i < 2000; i++) {
    const Recording::Progress g = r.progress();
    if (g.busy.empty() && g.last == pre) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return false;
}

// The seconds asked for, at the first bank's rate, in whole banks and the last one cut to fit; then the .json, with
// the first bank's stream and the gain as of the last bank. Both paths in the .pk48 as they came (the bits above
// their samples cleared), the last bank filled out with zeros; and the banks' numbers.
static void recording_packs_both_paths_then_its_json() {
  uint32_t seq = 100;  // the banks' numbers
  TempDir d;
  const std::string pre = d / "watch";
  RecWords w;
  Recording r;
  const Recording::Stream s{40e6, 5770e6, -1e6, 15};
  Recording::Progress g = r.progress();
  CHECK(g.waiting.empty() && g.busy.empty() && g.last.empty() && g.last_end == Recording::End::None);
  r.bank(s, seq++, w.data(), kRecBank);  // nothing asked for: nothing written
  CHECK(file_size(pre + ".pk48") < 0);
  r.request(1.0 / 1024, pre);  // 39062.5 samples at 40 MS/s: 9 banks and 2198 samples of a 10th
  g = r.progress();
  CHECK(g.waiting == pre && g.busy.empty() && g.done_s == 0 && g.total_s == 0);
  for (int i = 0; i < 9; i++) r.bank(s, seq++, w.data(), kRecBank);
  CHECK(file_size(pre + ".pk48") >= 0 && file_size(pre + ".json") < 0);
  g = r.progress();  // under way: how far, in the seconds of its first bank's rate
  CHECK(g.waiting.empty() && g.busy == pre && g.last.empty() && g.last_end == Recording::End::None);
  CHECK(std::fabs(g.done_s - 9.0 * kRecBank / 40e6) < 1e-12 && std::fabs(g.total_s - 39062 / 40e6) < 1e-12);
  CHECK(!g.writing_out);
  Recording::Stream last = s;
  last.centre_hz = 5775e6, last.gain_db = 9;
  seq += 2;  // (two banks lost before this one)
  r.bank(last, seq++, w.data(), kRecBank);
  g = r.progress();  // all of it taken: being written out, or written
  CHECK(g.busy.empty() ? g.last == pre : g.busy == pre && g.writing_out && g.done_s == g.total_s);
  CHECK(rec_ended(r, pre));
  g = r.progress();  // ended whole: its .json is written by now
  CHECK(g.waiting.empty() && g.busy.empty() && g.done_s == 0 && !g.writing_out && g.last_end == Recording::End::Whole);
  CHECK(file_text(pre + ".json") ==
        "{\"format\":\"pk48\",\"sample_rate\":40000000,\"centre_hz\":5770000000,\"shift_hz\":-1000000,"
        "\"samples\":39062,\"source\":\"fpvDROID watch\",\"gain_db\":9,\"pk48\":\"watch.pk48\",\"path\":\"ab\","
        "\"dma\":4,\"seq\":\"watch.seq\",\"bank_samples\":4096,\"left_out\":0}\n");
  // the number of each bank written: the two lost before the last one show as a step
  const std::string rs = file_text(pre + ".seq");
  uint32_t numbers[10] = {};
  CHECK(rs.size() == sizeof numbers);
  std::memcpy(numbers, rs.data(), std::min(rs.size(), sizeof numbers));
  CHECK(numbers[0] == 101 && numbers[8] == 109 && numbers[9] == 112);
  // wifi-sdr's own reading of it: its file header, then ten banks, the last filled out with zeros
  const std::string pk = file_text(pre + ".pk48");
  const auto *p = reinterpret_cast<const uint8_t *>(pk.data());
  uint16_t layout = 9;
  CHECK(wsdr::pk48::read_file_header(p, pk.size(), &layout) == kRecBank && layout == 0);
  std::vector<uint64_t> words(kRecBank);
  size_t at = wsdr::pk48::kFileHeader, banks = 0;
  while (at < pk.size()) {
    const size_t used =
        wsdr::pk48::decode(p + at, pk.size() - at, kRecBank, reinterpret_cast<uint8_t *>(words.data()), 0);
    if (!used) break;
    at += used, banks++;
  }
  CHECK(at == pk.size() && banks == 10);
  const size_t in_last = 39062 % kRecBank;
  CHECK(words[in_last - 1] == (w.w[in_last - 1] & ((uint64_t(1) << 48) - 1)) && words[in_last] == 0);
  // the tools' reading: every sample of both paths, to where the .json says it ends
  const std::vector<int16_t> a = rec_path(pre, 0), b = rec_path(pre, 1);
  CHECK(a.size() == 2 * 39062 && b.size() == 2 * 39062);
  bool same = a.size() == 2 * 39062 && b.size() == 2 * 39062;
  for (size_t i = 0; same && i < 39062; i++) {
    const int k = static_cast<int>(i % kRecBank % 1000);
    same = a[2 * i] == k * 16 && a[2 * i + 1] == -k * 16 && b[2 * i] == -48 && b[2 * i + 1] == 80;
  }
  CHECK(same);
  // done: the banks after it are not written
  const long long size = file_size(pre + ".pk48");
  r.bank(s, seq++, w.data(), kRecBank);
  CHECK(file_size(pre + ".pk48") == size && r.progress().busy.empty());
}

// PREFIX.seq that cannot be written: none, and no "seq" in the .json; the rate the first bank's (20 MS/s).
static void recording_without_its_seq() {
  uint32_t seq = 100;  // the banks' numbers
  TempDir d;
  const std::string pre = d / "solo";
  std::filesystem::create_directory(pre + ".seq");  // a folder in the file's place
  RecWords w;
  Recording r;
  const Recording::Stream s{20e6, 5800e6, 0, 15};
  r.request(1.0 / 2048, pre);  // 9765.625 samples at 20 MS/s: 2 banks and 1573 samples of a 3rd
  for (int i = 0; i < 4; i++) r.bank(s, seq++, w.data(), kRecBank);
  CHECK(rec_ended(r, pre));
  CHECK(file_text(pre + ".json") == "{\"format\":\"pk48\",\"sample_rate\":20000000,\"centre_hz\":5800000000,"
                                    "\"shift_hz\":0,\"samples\":9765,\"source\":\"fpvDROID watch\",\"gain_db\":15,"
                                    "\"pk48\":\"solo.pk48\",\"path\":\"ab\",\"dma\":4,\"bank_samples\":4096,"
                                    "\"left_out\":0}\n");
  CHECK(rec_path(pre, 0).size() == 2 * 9765);
}

// The packer and the writer that have fallen behind, their memory full: a bank with no room on the queue is left out
// of the recording (here a queue with no room at all), counted and said in the .json, and missing from the .seq; the
// recording still ends when its seconds of the stream have gone by.
static void recording_leaves_out_what_the_queue_has_no_room_for() {
  uint32_t seq = 100;
  TempDir d;
  const std::string pre = d / "full";
  RecWords w;
  Recording r(0);
  const Recording::Stream s{40e6, 5770e6, -1e6, 15};
  r.request(1.0 / 1024, pre);  // 10 banks
  for (int i = 0; i < 9; i++) r.bank(s, seq++, w.data(), kRecBank);
  Recording::Progress g = r.progress();
  CHECK(g.busy == pre && std::fabs(g.done_s - 9.0 * kRecBank / 40e6) < 1e-12);
  r.bank(s, seq++, w.data(), kRecBank);
  CHECK(rec_ended(r, pre));
  CHECK(r.progress().last_end == Recording::End::Whole);
  CHECK(file_size(pre + ".pk48") == static_cast<long long>(wsdr::pk48::kFileHeader) && file_size(pre + ".seq") == 0);
  CHECK(file_text(pre + ".json") ==
        "{\"format\":\"pk48\",\"sample_rate\":40000000,\"centre_hz\":5770000000,\"shift_hz\":-1000000,"
        "\"samples\":0,\"source\":\"fpvDROID watch\",\"gain_db\":15,\"pk48\":\"full.pk48\",\"path\":\"ab\","
        "\"dma\":4,\"seq\":\"full.seq\",\"bank_samples\":4096,\"left_out\":10}\n");
  // the next one starts afresh: its own bank left out, cut short
  r.request(1.0 / 1024, d / "next");
  r.bank(s, seq++, w.data(), kRecBank);
  r.close();
  CHECK(rec_ended(r, d / "next"));
  CHECK(file_text(d / "next.json").find(",\"left_out\":1,\"cut_short\":true}") != std::string::npos);
}

// A request waits for the recording under way (until its file is written), the last one asked counts and seconds 0
// takes one back; one whose file cannot be written is dropped. close() cuts a recording short (what was taken stays,
// written out after it returns, and its .json says so) and leaves the request waiting for the next watch.
static void recording_requests_wait_and_close_cuts_short() {
  uint32_t seq = 100;  // the banks' numbers
  TempDir d;
  RecWords w;
  Recording r;
  const Recording::Stream s{40e6, 5770e6, -1e6, 15};
  r.request(1, d / "missing/folder/rec");
  r.bank(s, seq++, w.data(), kRecBank);
  CHECK(file_size(d / "missing") < 0);
  Recording::Progress g = r.progress();  // said to have failed, nothing under way or waiting
  CHECK(g.waiting.empty() && g.busy.empty() && g.last == d / "missing/folder/rec" &&
        g.last_end == Recording::End::Failed);
  r.request(1.0 / 1024, d / "first");
  r.bank(s, seq++, w.data(), kRecBank);  // the dropped request did not stay: this one is taken up
  r.request(1.0 / 1024, d / "second");
  g = r.progress();  // under way, and another waiting for it to end; the last still the failed one
  CHECK(g.waiting == d / "second" && g.busy == d / "first" && g.last_end == Recording::End::Failed);
  r.request(1.0 / 1024, d / "third");
  for (int i = 0; i < 9; i++) r.bank(s, seq++, w.data(), kRecBank);  // the first ends with the 10th bank
  CHECK(rec_ended(r, d / "first"));
  CHECK(file_size(d / "first.json") > 0 && file_size(d / "third.pk48") < 0);
  g = r.progress();
  CHECK(g.waiting == d / "third" && g.busy.empty() && g.last == d / "first" && g.last_end == Recording::End::Whole);
  r.bank(s, seq++, w.data(), kRecBank);
  r.bank(s, seq++, w.data(), kRecBank);
  r.request(1.0 / 1024, d / "fourth");  // waits
  r.close();
  g = r.progress();  // cut short two banks in: being written out, not still being taken (or written already)
  CHECK(g.busy.empty() ? g.last == d / "third" : g.busy == d / "third" && g.writing_out && g.done_s < g.total_s);
  CHECK(rec_ended(r, d / "third"));
  CHECK(file_size(d / "second.pk48") < 0);
  CHECK(file_text(d / "third.json") ==  // its gain the last bank's; cut_short
        "{\"format\":\"pk48\",\"sample_rate\":40000000,\"centre_hz\":5770000000,\"shift_hz\":-1000000,"
        "\"samples\":8192,\"source\":\"fpvDROID watch\",\"gain_db\":15,\"pk48\":\"third.pk48\",\"path\":\"ab\","
        "\"dma\":4,\"seq\":\"third.seq\",\"bank_samples\":4096,\"left_out\":0,\"cut_short\":true}\n");
  CHECK(rec_path(d / "third", 1).size() == 2 * 8192 && file_size(d / "third.seq") == 8);
  g = r.progress();  // cut short; the fourth still waiting
  CHECK(g.waiting == d / "fourth" && g.busy.empty() && g.last == d / "third" && g.last_end == Recording::End::Cut);
  r.close();  // nothing under way: nothing changes
  CHECK(r.progress().last == d / "third" && r.progress().last_end == Recording::End::Cut);
  r.bank(s, seq++, w.data(), kRecBank);  // the next watch takes the request up
  CHECK(file_size(d / "fourth.pk48") >= 0);
  r.close();
  CHECK(rec_ended(r, d / "fourth"));
  r.request(1, d / "fifth");
  r.request(0, d / "fifth");
  CHECK(r.progress().waiting.empty());
  r.bank(s, seq++, w.data(), kRecBank);
  CHECK(file_size(d / "fifth.pk48") < 0);
  CHECK(r.progress().last == d / "fourth" && r.progress().last_end == Recording::End::Cut);
}

// A capture's banks (capture_pack.h) and their reading back (tools/iq_file.h): wifi-sdr's pk48 decoder (after its
// file header) and the tools' reader both give every sample of both antennas as they went in, the last bank filled
// out with zeros and the samples cut where the .json says; the reader also takes a capture of fpvDROID 1.0.1, which
// had no file header, and refuses one of an 8812CU's words.
static void a_capture_packs_losslessly_and_reads_back() {
  TempDir d;
  const size_t bank = 4096;
  const uint64_t n = 3 * bank + 1000;  // the last bank part filled
  std::vector<int16_t> a(2 * n), b(2 * n);
  std::mt19937 rng(5);
  for (size_t i = 0; i < 2 * n; i++) {
    a[i] = static_cast<int16_t>((static_cast<int>(i % 4096) - 2048) * 16);  // every 12-bit value, the extremes too
    b[i] = static_cast<int16_t>((static_cast<int>(rng() % 61) - 30) * 16);  // noise
  }
  {  // path A as a .cs16 too, which the reader takes as it is
    FILE *f = std::fopen((d / "cap.cs16").c_str(), "wb");
    std::fwrite(a.data(), 2, a.size(), f);
    std::fclose(f);
  }
  std::vector<uint8_t> pk(wsdr::pk48::kFileHeader);
  capture_header(pk.data(), bank);
  std::vector<uint64_t> words(bank);
  std::vector<uint8_t> out(wsdr::pk48::max_bytes(bank));
  for (uint64_t at = 0; at < n; at += bank) {
    const size_t k = static_cast<size_t>(std::min<uint64_t>(bank, n - at));
    for (size_t i = 0; i < k; i++) words[i] = la_word(&a[2 * (at + i)], &b[2 * (at + i)]);
    const size_t len = pack_bank(words.data(), k, bank, out.data());
    pk.insert(pk.end(), out.begin(), out.begin() + len);
  }
  // never more than a field's 12 bits of its 16 (and a bank's header and widths): here less (57720 bytes), B's
  // noise taking 6
  CHECK(pk.size() < 6 * n && pk.size() > n);
  // wifi-sdr's decoder: the file header (the banks' length, layout 0: the 8812BU's words), then four banks, the words
  // as wifi-sdr ships them
  constexpr size_t kHead = wsdr::pk48::kFileHeader;
  uint16_t layout = 9;
  CHECK(wsdr::pk48::read_file_header(pk.data(), pk.size(), &layout) == bank && layout == 0);
  std::vector<uint64_t> got(4 * bank);
  size_t at = kHead;
  for (size_t k = 0; k < 4; k++) {
    const size_t used = wsdr::pk48::decode(pk.data() + at, pk.size() - at, bank,
                                           reinterpret_cast<uint8_t *>(got.data() + k * bank), layout);
    CHECK(used > 0);
    at += used;
  }
  CHECK(at == pk.size());
  bool same = true, zeros = true;
  const auto field = [](uint64_t w, int k) { return static_cast<int16_t>(static_cast<uint16_t>((w >> (12 * k)) << 4)); };
  for (size_t i = 0; i < 4 * bank; i++) {
    if (i < n)
      same = same && field(got[i], 0) == a[2 * i] && field(got[i], 1) == a[2 * i + 1] &&
             field(got[i], 2) == b[2 * i] && field(got[i], 3) == b[2 * i + 1];
    else
      zeros = zeros && got[i] == 0;
  }
  CHECK(same && zeros);
  // NAME.pk48 with its .json, as the app's zip has them: path A by its name, path B as NAME_b.pk48; and as fpvDROID
  // 1.0.1 wrote them, with no file header (old.pk48); one of an 8812CU's words (layout 1) is refused
  const auto capture = [&](const std::string &name, const uint8_t *p, size_t len) {
    FILE *f = std::fopen((d / (name + ".pk48").c_str()).c_str(), "wb");
    std::fwrite(p, 1, len, f);
    std::fclose(f);
    std::ofstream(d / (name + ".json").c_str())
        << "{\"format\":\"pk48\",\"sample_rate\":40000000,\"samples\":" << n << ",\"bank_samples\":" << bank
        << ",\"path\":\"ab\",\"dma\":4}\n";
  };
  capture("cap", pk.data(), pk.size());
  capture("old", pk.data() + kHead, pk.size() - kHead);
  std::vector<uint8_t> cu = pk;
  cu[6] = 1;  // the file header's layout
  capture("cu", cu.data(), cu.size());
  const auto read_all = [](IqFile &f, uint64_t from, size_t most) {
    std::vector<int16_t> v(2 * most);
    f.seek(from);
    size_t got_n = 0, step;
    while (got_n < most && (step = f.read(v.data() + 2 * got_n, std::min<size_t>(777, most - got_n))) > 0) got_n += step;
    v.resize(2 * got_n);
    return v;
  };
  IqFile fa, fb, fc, fo, fob;
  CHECK(fa.open(d / "cap.pk48") && fb.open(d / "cap_b.pk48") && fc.open(d / "cap.cs16"));
  CHECK(fo.open(d / "old.pk48") && fob.open(d / "old_b.pk48") && !IqFile().open(d / "cu.pk48"));
  CHECK(fa.pairs() == n && fb.pairs() == n && fc.pairs() == n && fo.pairs() == n && fob.pairs() == n);
  CHECK(read_all(fa, 0, n + 10) == a && read_all(fb, 0, n + 10) == b && read_all(fc, 0, n + 10) == a);
  CHECK(read_all(fo, 0, n + 10) == a && read_all(fob, 0, n + 10) == b);
  const std::vector<int16_t> mid_a(a.begin() + 2 * (2 * bank - 5), a.begin() + 2 * (2 * bank + 5));
  CHECK(read_all(fa, 2 * bank - 5, 10) == mid_a && read_all(fc, 2 * bank - 5, 10) == mid_a);  // across a bank
  CHECK(fa.tell() == 2 * bank + 5 && fc.tell() == 2 * bank + 5);
  int16_t one[2];
  CHECK(fa.seek(n) && fa.read(one, 1) == 0 && !fa.seek(n + 1));
  CHECK(!IqFile().open(d / "none.pk48") && !IqFile().open(d / "none_b.pk48"));
}

// ----------------------------------------------------------------------------------- BlindSpotRepair
// A strong FM video carrier as the chip gives it, bank after bank: lines whose sync tip sits 0.2 MHz from the
// stream's centre and whose picture sits 2.6 MHz from it, with a running mean of 5.6 us taken off (the chip's DC
// filter). limit > 0: I and Q each cut off there (a signal too strong for the chip).
struct ChipStream {
  double fs;
  float limit = 0;
  double ph = 0.3;
  cf mean{};
  size_t at = 0;
  std::vector<cf> bank() {
    std::vector<cf> y(kRecBank);
    const float g = static_cast<float>(1 / (5.6e-6 * fs));
    const size_t line = static_cast<size_t>(63.55e-6 * fs), tip = static_cast<size_t>(4.7e-6 * fs);
    for (cf &v : y) {
      ph = std::remainder(ph + 2 * M_PI * (at++ % line < tip ? 0.2e6 : 2.6e6) / fs, 2 * M_PI);
      const cf x(static_cast<float>(1000 * std::cos(ph)), static_cast<float>(1000 * std::sin(ph)));
      mean += g * (x - mean);
      v = x - mean;
      if (limit > 0) v = cf(std::clamp(v.real(), -limit, limit), std::clamp(v.imag(), -limit, limit));
    }
    return y;
  }
};

// `banks` of the chip's stream through the repair, the same samples as path A and (with_b) as path B, a bank
// every `ms` of the clock from t on. How many of them came out changed, on each path.
struct Changed {
  int a = 0, b = 0;
};
static Changed repair(BlindSpotRepair &r, ChipStream &chip, const BlindSpotRepair::Stream &s, int banks,
                      bool with_b = false, int64_t *t = nullptr, int64_t ms = 0) {
  Changed n;
  for (int i = 0; i < banks; i++) {
    const std::vector<cf> y = chip.bank();
    std::vector<cf> a = y, b = y;
    r.bank(s, r.wanted(s.shift_hz), t ? *t : 0, a, with_b ? &b : nullptr);
    if (t) *t += ms;
    n.a += a != y;
    n.b += b != y;
  }
  return n;
}

static constexpr BlindSpotRepair::Stream kOnChannel{20e6, 0, 15};
// (a stage is sure of a stream's own offset after some 17 banks, and puts nothing back before)
static constexpr int kRepairBanks = 40;

// At work where the chip's DC point is near the carrier (always at 20 MS/s; not beside the channel at 40 MS/s),
// unless the setting or the debug switch says not; either is taken up by the next bank.
static void repair_where_the_blind_spot_is_in_the_picture() {
  for (double shift : {0.0, 2.5e6, -2.5e6, 6e6, -6e6}) {
    BlindSpotRepair r;
    ChipStream chip{40e6};
    const bool near = std::fabs(shift) < 5e6;
    CHECK((repair(r, chip, {40e6, shift, 15}, kRepairBanks).a > 0) == near);
  }
  BlindSpotRepair r;
  ChipStream chip{20e6};
  r.set_wanted(false);
  CHECK(repair(r, chip, kOnChannel, kRepairBanks).a == 0);
  r.set_wanted(true);  // no retune: the next banks have it
  CHECK(repair(r, chip, kOnChannel, kRepairBanks).a > 0);
  r.set_allowed(false);  // KP_DC=0, whatever the setting says
  CHECK(repair(r, chip, kOnChannel, kRepairBanks).a == 0);
  r.set_allowed(true);
  r.set_wanted(false);
  CHECK(repair(r, chip, kOnChannel, kRepairBanks).a == 0);
}

// Path B's samples go through a stage of their own, when they are given: an antenna that joins later starts its
// own way in, and path A's goes on.
static void repair_each_path_by_its_own_stage() {
  BlindSpotRepair r;
  ChipStream chip{20e6};
  const Changed alone = repair(r, chip, kOnChannel, kRepairBanks);
  CHECK(alone.a > 0 && alone.b == 0);
  const Changed first = repair(r, chip, kOnChannel, 1, true);
  CHECK(first.a == 1 && first.b == 0);  // B's stage has only now seen its first bank
  const Changed both = repair(r, chip, kOnChannel, kRepairBanks, true);
  CHECK(both.a == kRepairBanks && both.b > 0);
}

// A new stream (another carrier or rate, a watch started again) has the stages start afresh: nothing is put back
// until they know it.
static void repair_starts_afresh_with_a_new_stream() {
  BlindSpotRepair r;
  ChipStream chip{20e6};
  CHECK(repair(r, chip, kOnChannel, kRepairBanks).a > 0);
  CHECK(repair(r, chip, kOnChannel, 1).a == 1);  // at work on every bank by now
  r.new_stream();
  CHECK(repair(r, chip, kOnChannel, 1).a == 0);
  CHECK(repair(r, chip, kOnChannel, kRepairBanks).a > 0);
}

// What the log says, every kLookMs of the caller's clock while at work: that the filter is undone, or left as it
// is, at each change (and again for a new stream); a signal too strong for the adapter once more than half of the
// samples since the last look were clipped, and no longer once under a tenth were.
static std::vector<std::string> g_repair_log;
static int repair_said(const char *what) {
  int n = 0;
  for (const std::string &line : g_repair_log) n += line.find(what) != std::string::npos;
  return n;
}
static void repair_says_what_it_finds() {
  g_repair_log.clear();
  set_log_sink([](LogLevel, const char *line) { g_repair_log.push_back(line); });
  BlindSpotRepair r;
  ChipStream chip{20e6};
  int64_t t = 1000;
  const int64_t ms = BlindSpotRepair::kLookMs / 20;  // a look every 20 banks
  repair(r, chip, kOnChannel, 60, false, &t, ms);
  CHECK(repair_said("DC filter undone") == 1 && repair_said("left as it is") == 0);
  CHECK(repair_said("too strong") == 0);
  chip.limit = 930;  // the carrier is 1000: clipped
  repair(r, chip, kOnChannel, 60, false, &t, ms);
  CHECK(repair_said("signal too strong for the adapter") == 1);
  repair(r, chip, kOnChannel, 60, false, &t, ms);  // it stays so: said once
  CHECK(repair_said("too strong") == 1);
  chip.limit = 0;
  repair(r, chip, kOnChannel, 200, false, &t, ms);
  CHECK(repair_said("signal no longer too strong for the adapter") == 1 && repair_said("too strong") == 2);
  r.new_stream();
  repair(r, chip, kOnChannel, 1, false, &t, ms);
  CHECK(repair_said("DC filter undone") == 2);
  r.set_wanted(false);
  repair(r, chip, kOnChannel, 2, false, &t, ms);
  CHECK(repair_said("left as it is") == 1);
  set_log_sink(nullptr);
}

// ----------------------------------------------------------------------------------------- BankOrder
// What each bank taken is to the one before it (bank_order.h): the next number of its run follows on; banks lost
// between the two are counted; another run of the stream, and the first bank of all, follow on from nothing; and a
// number that did not go up follows on from nothing either.
static void banks_in_their_order() {
  BankOrder o;
  CHECK(o.next(7, 1).restarted);
  CHECK(o.next(8, 1).follows());
  const BankOrder::Step lost = o.next(11, 1);
  CHECK(!lost.restarted && lost.missing == 2 && !lost.follows());
  const BankOrder::Step again = o.next(0, 2);
  CHECK(again.restarted && again.missing == 0 && !again.follows());
  CHECK(o.next(1, 2).follows());
  CHECK(!o.next(1, 2).follows() && !o.next(0, 2).follows());
  o.reset();
  CHECK(o.next(1, 2).restarted);
}

// ----------------------------------------------------------------------------------------- BankHoles
// The quarters of a bank lost on the way (bank_holes.h). Its runs, the samples that came and the holes by turns, are
// the bank from end to end, each sample in a run of its own kind, whichever quarters are holes; a bank without holes
// is one run, whatever its length. zero() leaves zeros in the holes of the bank's words and nothing else changed.
static void a_banks_holes_in_runs() {
  constexpr size_t kBank = BankHoles::kBank, kAt = BankHoles::kAt, kQuarter = BankHoles::kQuarter;
  for (unsigned bits = 0; bits < 16; bits++) {
    const BankHoles holes{static_cast<uint8_t>(bits)};
    const auto in_hole = [&](size_t i) { return i >= kAt && (bits >> ((i - kAt) / kQuarter) & 1); };
    size_t at = 0, runs = 0;
    bool right = true, before = false;
    holes.runs(kBank, [&](size_t from, size_t to, bool hole) {
      right &= from == at && to > from && (runs == 0 || hole != before);
      for (size_t i = from; i < to; i++) right &= hole == in_hole(i);
      at = to, before = hole, runs++;
    });
    CHECK(right && at == kBank && static_cast<bool>(holes) == (bits != 0));
    std::vector<uint8_t> words(8 * kBank, 0x5A);
    holes.zero(words.data());
    bool zeros = true;
    for (size_t i = 0; i < 8 * kBank; i++) zeros &= words[i] == (in_hole(i / 8) ? 0 : 0x5A);
    CHECK(zeros);
  }
  int whole = 0;
  BankHoles{}.runs(1000, [&](size_t from, size_t to, bool hole) { whole += from == 0 && to == 1000 && !hole ? 1 : 100; });
  CHECK(whole == 1);
  // the patterns tests and tools make such banks with: the ten of one and two holes, round and round
  unsigned seen = 0;
  for (size_t i = 0; i < 10; i++) {
    const uint8_t bits = BankHoles::pattern(i).bits;
    CHECK(bits && bits < 16 && __builtin_popcount(bits) <= 2 && bits == BankHoles::pattern(i + 10).bits);
    seen |= 1u << bits;
  }
  CHECK(__builtin_popcount(seen) == 10);
}

// The noise an analog watch has in a bank's holes (noise_in_holes): as strong as the rest of that path of the bank,
// both its I and its Q, about nothing; what came is left as it came. Path by path: a path ten times weaker gets
// noise ten times weaker.
static void noise_in_a_banks_holes_is_as_strong_as_the_rest() {
  constexpr size_t kBank = BankHoles::kBank;
  std::mt19937 rng(5);
  for (const float level : {300.f, 30.f}) {
    std::normal_distribution<float> nd(0, level);
    for (const unsigned bits : {0x1u, 0x8u, 0x6u, 0x9u}) {
      const BankHoles holes{static_cast<uint8_t>(bits)};
      std::vector<cf> came(kBank);
      for (cf &v : came) v = cf(nd(rng), nd(rng));
      std::vector<cf> bank = came;
      holes.runs(kBank, [&](size_t from, size_t to, bool hole) {
        if (hole) std::fill(bank.begin() + from, bank.begin() + to, cf(0));  // as the stream hands it on
      });
      uint32_t seed = 1;
      noise_in_holes(bank.data(), holes, seed);
      double p_i = 0, p_q = 0, sum_i = 0, sum_q = 0, n = 0;
      bool kept = true;
      holes.runs(kBank, [&](size_t from, size_t to, bool hole) {
        for (size_t i = from; i < to; i++) {
          if (!hole) {
            kept &= bank[i] == came[i];
            continue;
          }
          p_i += bank[i].real() * bank[i].real(), p_q += bank[i].imag() * bank[i].imag();
          sum_i += bank[i].real(), sum_q += bank[i].imag(), n++;
        }
      });
      CHECK(kept && n == __builtin_popcount(bits) * BankHoles::kQuarter);
      CHECK(std::fabs(std::sqrt(p_i / n) - level) < 0.05 * level && std::fabs(std::sqrt(p_q / n) - level) < 0.05 * level);
      CHECK(std::fabs(sum_i / n) < 0.05 * level && std::fabs(sum_q / n) < 0.05 * level);
      CHECK(seed != 1);  // (the next bank's holes get other noise)
    }
  }
}

// --------------------------------------------------------------------------------------------- Steps
// A bank of n samples, each valued seq: what a capture holds says which banks went into it.
static std::vector<cf> bank_of(uint64_t seq, size_t n = 100) {
  return std::vector<cf>(n, cf(static_cast<float>(seq), 0));
}

// A step lets kSettleBanks go by, then takes the samples it needs in a row, across banks; the next step starts over
// at its first bank, and until then the last capture stays.
static void steps_settle_then_capture() {
  Steps s;
  s.start({5650e6, 5680e6}, 250);
  CHECK(!s.done() && s.hz() == 5650e6);
  uint64_t seq = 0;
  bool early = false;
  for (; seq < Steps::kSettleBanks; seq++) early = early || s.take(bank_of(seq), seq, 1, 5650e6);
  CHECK(!early && s.iq().empty());
  CHECK(!s.take(bank_of(seq), seq, 1, 5650e6));
  seq++;
  CHECK(!s.take(bank_of(seq), seq, 1, 5650e6));
  seq++;
  CHECK(s.take(bank_of(seq), seq, 1, 5650e6));
  const auto x = s.iq();
  CHECK(x.size() == 250 && x.front().real() == Steps::kSettleBanks && x.back().real() == Steps::kSettleBanks + 2);
  CHECK(s.centre_hz() == 5650e6);
  CHECK(s.next() && s.hz() == 5680e6 && s.at() == 1);
  CHECK(s.iq().size() == 250);
  seq++;
  CHECK(!s.take(bank_of(seq), seq, 1, 5680e6) && s.iq().empty());  // settling again
  CHECK(!s.next() && s.done() && s.at() == 2);
}

// A gap starts the capture over, kRestarts times; after that it is taken with its gaps. want() takes more of the
// same step.
static void steps_start_over_after_a_gap_but_not_for_ever() {
  Steps s;
  s.start({5650e6}, 300);
  uint64_t seq = 0;
  for (; seq < Steps::kSettleBanks; seq++) s.take(bank_of(seq), seq, 1, 5650e6);
  s.take(bank_of(seq), seq, 1, 5650e6);
  for (int r = 0; r < Steps::kRestarts; r++) {
    seq += 2;  // one lost on the way
    s.take(bank_of(seq), seq, 1, 5650e6);
  }
  CHECK(s.iq().size() == 100 && s.iq().front().real() == seq);
  seq += 2;
  CHECK(!s.take(bank_of(seq), seq, 1, 5650e6) && s.iq().size() == 200);  // this gap stays in
  seq++;
  CHECK(s.take(bank_of(seq), seq, 1, 5650e6));
  s.want(450);
  seq++;
  CHECK(!s.take(bank_of(seq), seq, 1, 5650e6));
  seq++;
  CHECK(s.take(bank_of(seq), seq, 1, 5650e6) && s.iq().size() == 450);
  // a stream restart (a new generation, its count from 0) is a gap too
  Steps t;
  t.start({5650e6}, 150);
  for (seq = 0; seq < Steps::kSettleBanks; seq++) t.take(bank_of(seq), seq, 1, 5650e6);
  t.take(bank_of(seq), seq, 1, 5650e6);
  CHECK(!t.take(bank_of(0), 0, 2, 5650e6) && t.iq().size() == 100 && t.iq().front().real() == 0);
}

// ---------------------------------------------------------------------------------------- Combiner

// Two antennas' worth of one transmitter, n samples at 40 MS/s. A carrier of constant envelope whose frequency
// wanders like FM video (rms 0.4 rad a sample, ~2.5 MHz, with a correlation time of ~10 samples), made on a grid
// kFine times finer than the samples so that path B can lead path A by a fraction of a sample: B = j A / 2, `lead`
// samples ahead (in steps of 1 / kFine; negative: behind). Each path has noise of its own (~27 dB SNR on A).
// flat: a bare carrier instead, which correlates the same at every lag (no lag can be told, as on a flat picture).
// amp_a, amp_b: each path's carrier size at sample i instead of 1000 and 500 (a fade); phase_a: A's phase at each
// sample, as sent.
struct TwoPaths {
  std::vector<cf> a, b;
};
using Amp = std::function<float(size_t)>;

static TwoPaths two_paths(size_t n, double lead, bool flat, unsigned seed, const Amp &amp_a = nullptr,
                          const Amp &amp_b = nullptr, std::vector<double> *phase_a = nullptr) {
  constexpr int kFine = 10, kPad = 16;  // fine steps a sample; samples generated either side for the lead
  const int lb = static_cast<int>(std::lround(lead * kFine));
  std::mt19937 rng(seed);
  std::normal_distribution<float> nd(0.f, 1.f);
  // the frequency, a sample at a time: white noise through a one-pole low-pass (alpha 0.1: rms out = in * 0.229)
  const size_t m = n + 2 * kPad;
  std::vector<double> w(m + 1);
  double u = 0;
  for (size_t i = 0; i <= m; i++) {
    u += (1.74 * nd(rng) - u) * 0.1;
    w[i] = flat ? 0.3 : u;
  }
  // the phase on the fine grid (the frequency straight between samples), kept where either path needs it
  std::vector<double> ph(m * kFine + 1);
  double p = 0;
  for (size_t i = 0; i < m; i++)
    for (int f = 0; f < kFine; f++) {
      ph[i * kFine + f] = p;
      p += (w[i] + (w[i + 1] - w[i]) * f / kFine) / kFine;
    }
  ph[m * kFine] = p;
  TwoPaths t;
  t.a.resize(n);
  t.b.resize(n);
  if (phase_a) phase_a->resize(n);
  for (size_t i = 0; i < n; i++) {
    const double pa = ph[(i + kPad) * kFine], pb = ph[(i + kPad) * kFine + lb];
    const double ga = amp_a ? amp_a(i) : 1000, gb = amp_b ? amp_b(i) : 500;
    t.a[i] = cf(static_cast<float>(ga * std::cos(pa)) + 30 * nd(rng), static_cast<float>(ga * std::sin(pa)) + 30 * nd(rng));
    t.b[i] = cf(static_cast<float>(-gb * std::sin(pb)) + 30 * nd(rng), static_cast<float>(gb * std::cos(pb)) + 30 * nd(rng));
    if (phase_a) (*phase_a)[i] = pa;
  }
  return t;
}

// The banks of t through the combiner, as the radio hands them over (8192 samples, ~205 us at 40 MS/s), and what
// came out. Each process() gives the measurement one slice, and 64 slices make a verdict: 64 banks are one
// measurement.
static constexpr size_t kBank = 8192, kVerdict = 64 * kBank;

static std::vector<cf> feed(Combiner &c, const TwoPaths &t, size_t from = 0, size_t to = SIZE_MAX) {
  std::vector<cf> out;
  std::vector<cf> a(kBank);
  for (size_t at = from; at + kBank <= std::min(to, t.a.size()); at += kBank) {
    std::copy(t.a.begin() + at, t.a.begin() + at + kBank, a.begin());
    c.process(a.data(), t.b.data() + at, kBank);
    out.insert(out.end(), a.begin(), a.end());
  }
  return out;
}

static void combiner_starts_with_no_offset() {
  Combiner c(40e6);
  const Combiner::Stats s = c.take_stats();
  CHECK(s.lag == 0 && !s.lag_measured);
}

static void combiner_measures_the_offset() {
  for (const int lead : {6, 3, 0, -1}) {
    const TwoPaths t = two_paths(2 * kVerdict, lead, false, 11 + lead);
    Combiner c(40e6);
    feed(c, t, 0, kVerdict);
    Combiner::Stats s = c.take_stats();
    CHECK(s.lag == lead && s.lag_measured);
    // and with it undone, the two paths are the one signal (but for the noise)
    feed(c, t, kVerdict);
    s = c.take_stats();
    CHECK(s.coherence > 0.95f);
  }
}

// A flat picture lets no lag stand out: the combiner keeps what it has, a measured lag or the 0 it started from.
// (A verdict is followed by half a second without measuring; reset() starts a measurement at once.)
static void combiner_flat_picture_keeps_what_it_has() {
  Combiner c(40e6);
  feed(c, two_paths(kVerdict, 6, true, 3));
  Combiner::Stats s = c.take_stats();
  CHECK(s.lag == 0 && !s.lag_measured);
  c.reset(40e6);  // a new carrier with something in its picture
  feed(c, two_paths(kVerdict, 6, false, 4));
  CHECK(c.take_stats().lag == 6);
  c.reset(40e6);  // and another, on which nothing can be measured
  feed(c, two_paths(kVerdict, 6, true, 5));
  s = c.take_stats();
  CHECK(s.lag == 6 && s.lag_measured);
}

// The offset belongs to the adapter: a new carrier or a fallback starts from the one measured at its rate.
static void combiner_keeps_a_measured_offset_per_rate() {
  Combiner c(40e6);
  feed(c, two_paths(kVerdict, 6, false, 6));
  CHECK(c.take_stats().lag == 6);
  c.reset(40e6);
  Combiner::Stats s = c.take_stats();
  CHECK(s.lag == 6 && s.lag_measured);
  c.reset(20e6);  // nothing measured at 20 MS/s yet
  s = c.take_stats();
  CHECK(s.lag == 0 && !s.lag_measured);
  feed(c, two_paths(kVerdict, 3, false, 7));
  CHECK(c.take_stats().lag == 3);
  c.reset(40e6);
  CHECK(c.take_stats().lag == 6);
  c.reset(20e6);
  CHECK(c.take_stats().lag == 3);
}

// Half way between two samples the verdict stays with the lag in use while the other is about as good, so that it
// does not flip between them. The 0 a stream starts from is not a lag in use in that sense: the first verdict on
// an offset of -0.6 samples (lag -1 a little better than lag 0) is -1.
static void combiner_first_verdict_is_not_held_to_the_start() {
  const TwoPaths t = two_paths(kVerdict, -0.6, false, 8);
  Combiner c(40e6);
  feed(c, t);
  const Combiner::Stats s = c.take_stats();
  CHECK(s.lag == -1 && s.lag_measured);
  // measured, it is held: the same offset on a new carrier, now with lag 0 a little better, stays at -1
  c.reset(40e6);
  feed(c, two_paths(kVerdict, -0.4, false, 9));
  CHECK(c.take_stats().lag == -1);
}

// A weak signal on noise like the adapter's: a little heavier-tailed than Gaussian (each sample's noise power 1.274
// or 0.726 times its mean at random, M4 / M2^2 = 2.15; the adapter's read 2.02 to 2.2 on the antenna recordings),
// which M2M4 reads as less than no signal. The carrier (FM-like, as two_paths) is 8.2 dB under the noise, so neither
// path's estimate reads a signal, yet one path has the picture: first neither (banks 0-60), then B (60-260), then A
// (260-460). Combining used to fall back to A alone, losing B's picture; now the stream is the path with the carrier
// (combine.h): B, then A again. In each check, how much of the stream is each path: per block, |out . conj(path)|
// over sqrt(|out|^2 |path|^2), the mean over the blocks (the weights' angle may move between blocks).
static void combiner_on_a_weak_signal_uses_the_path_with_the_carrier() {
  constexpr size_t kBanks = 460, kB = 60, kA = 260;
  const size_t n = kBanks * kBank;
  std::mt19937 rng(31);
  std::normal_distribution<float> nd(0.f, 1.f);
  std::bernoulli_distribution coin(0.5);
  const float g = std::sqrt(0.15f * 200);  // carrier size: S / N = 0.15 on noise of power 200 (10 a part)
  TwoPaths t;
  t.a.resize(n);
  t.b.resize(n);
  double u = 0, p = 0;
  for (size_t i = 0; i < n; i++) {
    u += (1.74 * nd(rng) - u) * 0.1;
    p += u;
    const cf carrier(static_cast<float>(g * std::cos(p)), static_cast<float>(g * std::sin(p)));
    const auto noise = [&] {
      const float k = 10 * std::sqrt(coin(rng) ? 1.274f : 0.726f);
      return cf(k * nd(rng), k * nd(rng));
    };
    t.a[i] = noise() + (i >= kA * kBank ? carrier : cf{});
    t.b[i] = noise() + (i >= kB * kBank && i < kA * kBank ? carrier : cf{});
  }
  Combiner c(40e6);
  const auto part = [&](const std::vector<cf> &out, const std::vector<cf> &path, size_t from) {
    double sum = 0;
    size_t blocks = 0;
    for (size_t at = 0; at + Combiner::kBlock <= out.size(); at += Combiner::kBlock, blocks++) {
      std::complex<double> dot{};
      double po = 0, pp = 0;
      for (size_t i = at; i < at + Combiner::kBlock; i++) {
        dot += std::complex<double>(out[i]) * std::conj(std::complex<double>(path[from + i]));
        po += std::norm(out[i]);
        pp += std::norm(path[from + i]);
      }
      sum += std::abs(dot) / std::sqrt(po * pp);
    }
    return sum / blocks;
  };
  feed(c, t, 0, 200 * kBank);  // B's carrier from bank 60: the noise's kurtosis is found, then B's reading comes up
  c.take_stats();
  std::vector<cf> out = feed(c, t, 200 * kBank, kA * kBank);
  Combiner::Stats s = c.take_stats();
  CHECK(s.snr_a_db < -20 && s.snr_b_db < -20);  // neither path's estimate reads a signal ...
  CHECK(s.b_share > 0.95);                      // ... and the stream is B
  CHECK(part(out, t.b, 200 * kBank) > 0.6 && part(out, t.a, 200 * kBank) < 0.2);
  feed(c, t, kA * kBank, 400 * kBank);  // the carrier over to A
  c.take_stats();
  out = feed(c, t, 400 * kBank, n);
  s = c.take_stats();
  CHECK(s.snr_a_db < -20 && s.snr_b_db < -20 && s.b_share < 0.05);
  CHECK(part(out, t.a, 400 * kBank) > 0.6 && part(out, t.b, 400 * kBank) < 0.2);
}

// The reading that choice goes by (m2m4.h), on moments worked out instead of measured: a carrier of power S on
// noise of power N and kurtosis k has  M2 = S + N  and  M4 = S^2 + 4 S N + k N^2.  Noise like the adapter's (k =
// 2.15) with a carrier 8.2 dB under it: the estimate with the Gaussian 2 reads no carrier, with the noise's own
// kurtosis it reads it right. A WeakReading finds that kurtosis while the path has no carrier (blocks that are the
// edge of a burst left out), keeps it once there is one (a carrier only lowers the path's kurtosis), and so reads
// the carrier.
static void weak_reading_reads_a_carrier_under_heavy_tailed_noise() {
  constexpr double kN = 200, kKurt = 2.15, kSnr = 0.15, kFs = 20e6;
  constexpr size_t kTenth = 2000;  // blocks of 1024 samples in a tenth of a second
  const auto m4 = [](double s, double k) { return s * s + 4 * s * kN + k * kN * kN; };
  const double s = kSnr * kN, m2 = s + kN;
  CHECK(m2m4_signal(m2, m4(s, kKurt)) == 0);
  CHECK(std::abs(m2m4_signal(m2, m4(s, kKurt), kKurt) - s) < 1e-6);
  // on Gaussian noise the short form reads it, and the one for any kurtosis gives the same number
  CHECK(std::abs(m2m4_signal(m2, m4(s, 2)) - s) < 1e-6 && m2m4_signal(m2, m4(s, 2), 2) == m2m4_signal(m2, m4(s, 2)));
  CHECK(m2m4_signal(0, 0) == 0 && m2m4_signal(0, 0, kKurt) == 0);  // an empty path
  WeakReading r;
  for (size_t i = 0; i < kTenth; i++) r.block(kN, m4(0, kKurt), kN, m4(0, kKurt), Combiner::kBlock, kFs);
  for (size_t i = 0; i < 100; i++) r.block(kN, m4(0, 5), kN, m4(0, kKurt), Combiner::kBlock, kFs);  // bursts' edges
  CHECK(r.snr() < 1e-6);  // noise alone reads as none
  for (size_t i = 0; i < kTenth; i++) r.block(m2, m4(s, kKurt), m2, m4(s, kKurt), Combiner::kBlock, kFs);
  CHECK(std::abs(r.snr() - kSnr) < 0.01);
  WeakReading empty;
  for (size_t i = 0; i < kTenth; i++) empty.block(0, 0, 0, 0, Combiner::kBlock, kFs);
  CHECK(empty.snr() == 0);
}

// Best (select): the cleaner path alone.
// How far each phase step of the output (the discriminator's reading) is from the transmitter's own: e[i] for the
// step into sample i, wrapped to +-pi (e[0] = 0).
static std::vector<double> phase_errors(const std::vector<cf> &out, const std::vector<double> &ph, size_t from) {
  std::vector<double> e(out.size());
  for (size_t i = 1; i < out.size(); i++)
    e[i] = std::remainder(std::arg(out[i] * std::conj(out[i - 1])) - (ph[from + i] - ph[from + i - 1]), 2 * M_PI);
  return e;
}

// A carrier size that goes from `from` to `to` (straight in dB) over banks [b0, b1), and stays there.
static Amp ramp(float from, float to, size_t b0, size_t b1, Amp before = nullptr) {
  return [=](size_t i) -> float {
    if (i < b0 * kBank) return before ? before(i) : from;
    const double f = std::min(1.0, static_cast<double>(i - b0 * kBank) / ((b1 - b0) * kBank));
    return static_cast<float>(from * std::pow(to / from, f));
  };
}

// Path A fades away (banks 24-32) and the stream goes over to B; A comes back (56-64), but with both clean nothing
// changes; then B fades (72-80) and it goes back to A. Each change keeps the carrier's phase running: B is A turned
// by 90 degrees (two_paths), so a change that did not turn with it would read 1.57 rad off at that sample.
static void combiner_select_takes_the_cleaner_path() {
  constexpr size_t kBanks = 96;
  const Amp a = ramp(3, 1000, 56, 64, ramp(1000, 3, 24, 32));
  const Amp b = ramp(500, 3, 72, 80);
  std::vector<double> ph;
  const TwoPaths t = two_paths(kBanks * kBank, 0, false, 21, a, b, &ph);
  Combiner c(40e6);
  c.reset(40e6, true);
  CHECK(c.select());
  std::vector<cf> out;
  const auto banks = [&](size_t b0, size_t b1) {  // banks [b0, b1) through, their output kept; the numbers
    const std::vector<cf> o = feed(c, t, b0 * kBank, b1 * kBank);
    out.insert(out.end(), o.begin(), o.end());
    return c.take_stats();
  };
  Combiner::Stats s = banks(0, 24);  // both clean: A, as it starts
  CHECK(s.active == 0 && s.switches == 0 && s.b_share == 0);
  // (27 and 21 dB as sent; the estimate reads low, as when combining: 24 and 20 there)
  CHECK(s.snr_a_db > 20 && s.snr_a_db < 30 && s.snr_b_db > 17 && s.snr_b_db < 24 && s.snr_c_db == s.snr_a_db);
  s = banks(24, 34);  // A fades: over to B
  CHECK(s.active == 1 && s.switches == 1);
  s = banks(34, 54);  // on B alone, A gone
  CHECK(s.active == 1 && s.switches == 0 && s.b_share == 1 && s.snr_c_db == s.snr_b_db && s.a_fade == 1 &&
        s.rescued == 1);
  s = banks(54, 70);  // A back, both clean: stays on B
  CHECK(s.active == 1 && s.switches == 0);
  s = banks(70, kBanks);  // B fades: back to A
  CHECK(s.active == 0 && s.switches == 1);
  // The phase through every change of path (they fall on the start of a block): no step there. And on B alone, the
  // picture is the transmitter's, B's noise and all.
  const std::vector<double> e = phase_errors(out, ph, 0);
  double worst = 0;
  for (size_t i = Combiner::kBlock; i < e.size(); i += Combiner::kBlock) worst = std::max(worst, std::abs(e[i]));
  CHECK(worst < 0.8);
  double sq = 0;
  for (size_t i = 36 * kBank; i < 54 * kBank; i++) sq += e[i] * e[i];
  CHECK(std::sqrt(sq / (18 * kBank)) < 0.15);
}

// Path B early by 6 samples: in select mode too the combiner measures that and delays B, so that on B the picture
// is where it is on A (B as it came would read the transmitter's phase 6 samples on).
static void combiner_select_lines_the_paths_up() {
  std::vector<double> ph;
  const TwoPaths t = two_paths(kVerdict + 24 * kBank, 6, false, 22, ramp(1000, 3, 64, 72), nullptr, &ph);
  Combiner c(40e6);
  c.reset(40e6, true);
  feed(c, t, 0, kVerdict);
  Combiner::Stats s = c.take_stats();
  CHECK(s.lag == 6 && s.lag_measured && s.active == 0);
  const std::vector<cf> out = feed(c, t, kVerdict, kVerdict + 24 * kBank);
  s = c.take_stats();
  CHECK(s.active == 1 && s.switches == 1);
  const std::vector<double> e = phase_errors(out, ph, kVerdict);
  double sq = 0;
  for (size_t i = 12 * kBank; i < out.size(); i++) sq += e[i] * e[i];
  CHECK(std::sqrt(sq / (out.size() - 12 * kBank)) < 0.15);
}

// Select is the combiner's own setting: a reset() that does not say keeps it, and one that does keeps the offsets
// measured as any reset() does.
static void combiner_select_is_kept_over_a_reset() {
  Combiner c(40e6);
  CHECK(!c.select());
  feed(c, two_paths(kVerdict, 6, false, 6));
  CHECK(c.take_stats().lag == 6);
  c.reset(40e6, true);
  Combiner::Stats s = c.take_stats();
  CHECK(c.select() && s.lag == 6 && s.lag_measured && s.active == 0);
  c.reset(20e6);
  CHECK(c.select() && c.take_stats().lag == 0);
  c.reset(40e6);
  CHECK(c.select() && c.take_stats().lag == 6);
  c.reset(40e6, false);
  CHECK(!c.select() && c.take_stats().lag == 6);
}

// The two paths of a call for the combiner to fetch (Combiner::Paths), from where they lie laid out.
struct LaidOut final : Combiner::Paths {
  const cf *a, *b;
  LaidOut(const cf *path_a, const cf *path_b) : a(path_a), b(path_b) {}
  void fetch(int path, size_t from, size_t n, cf *out) override {
    std::copy((path ? b : a) + from, (path ? b : a) + from + n, out);
  }
};

// Fetching its paths a block at a time, the combiner makes the stream it makes of them laid out, to the bit: with
// the paths in step and apart either way (the leading one delayed across blocks and calls), combining and in
// select mode, over calls of a bank and of odd lengths down to a sample, and across a cut().
static void combiner_fetching_its_paths_makes_the_same_stream() {
  static constexpr size_t kSizes[] = {kBank, kBank, 5000, 1, 1000, 37, kBank, 8, 1029, 3, 11, kBank};
  for (const int lead : {0, 5, -2})
    for (const bool select : {false, true}) {
      const TwoPaths t = two_paths(kVerdict + 40 * kBank, lead, false, 40 + lead);
      Combiner laid(40e6), fetching(40e6);
      laid.reset(40e6, select);
      fetching.reset(40e6, select);
      std::vector<cf> a(kBank), out(kBank);
      bool same = true;
      size_t call = 0;
      for (size_t at = 0; at + kBank <= t.a.size(); call++) {
        // whole banks until the offset is measured, then all sizes; a hole in the stream now and then
        const size_t n = at < kVerdict + kBank ? kBank : kSizes[call % std::size(kSizes)];
        if (call % 29 == 28) {
          laid.cut();
          fetching.cut();
          at += kBank / 2;
          if (at + kBank > t.a.size()) break;
        }
        std::copy(t.a.begin() + at, t.a.begin() + at + n, a.begin());
        laid.process(a.data(), t.b.data() + at, n);
        LaidOut paths(t.a.data() + at, t.b.data() + at);
        fetching.process(paths, out.data(), n);
        same = same && std::memcmp(a.data(), out.data(), n * sizeof(cf)) == 0;
        at += n;
      }
      CHECK(same);
      const Combiner::Stats sl = laid.take_stats(), sf = fetching.take_stats();
      CHECK(sl.lag == lead && sf.lag == lead && sf.lag_measured);
      CHECK(sl.snr_c_db == sf.snr_c_db && sl.b_share == sf.b_share && sl.coherence == sf.coherence);
    }
}

#if defined(__aarch64__)
// n words of two paths of whole numbers, as the radio's banks have them (la_word).
static std::vector<uint64_t> words_of(const std::vector<cf> &a, const std::vector<cf> &b) {
  std::vector<uint64_t> w(a.size());
  const auto top = [](float v) { return static_cast<int16_t>(std::clamp(std::lround(v), -2048L, 2047L) * 16); };
  for (size_t i = 0; i < w.size(); i++) {
    const int16_t x[2] = {top(a[i].real()), top(a[i].imag())}, y[2] = {top(b[i].real()), top(b[i].imag())};
    w[i] = la_word(x, y);
  }
  return w;
}
#endif

// A bank's words as its two paths (BankPaths): each path's samples as la_iq reads them, whatever is in the words' top
// 16 bits, one path as floats and both as integers; and what the gain's watch reads of them, every kStride-th sample
// once, whatever is fetched twice or not at all.
static void a_banks_words_as_its_two_paths() {
  std::mt19937_64 rng(5);
  std::vector<uint64_t> w(kBank);
  for (uint64_t &x : w) x = rng();
  const int16_t least[2] = {-32768, -32768}, most[2] = {32752, 32752};  // (12 bits, << 4)
  w[8] = la_word(least, most), w[17] = la_word(most, least), w[40] = 0, w[80] = ~uint64_t(0);
  std::vector<cf> path[2];
  LevelReading::Looked want[2];
  for (int p = 0; p < 2; p++) {
    for (const uint64_t x : w) {
      int16_t iq[2];
      la_iq(x, p, iq);
      path[p].push_back(cf(iq[0] / 16, iq[1] / 16));
    }
    LevelReading::look(path[p].data(), kBank, want[p]);
  }
  const auto near = [](float a, float b) { return std::abs(a - b) <= 1e-5f * std::abs(b) + 1; };
  const auto read_right = [&](BankPaths &b) {
    bool ok = true;
    for (int p = 0; p < 2; p++) {
      const LevelReading::Looked &l = b.looked(p);
      ok = ok && l.n == want[p].n && near(l.s1r, want[p].s1r) && near(l.s1i, want[p].s1i) && near(l.s2, want[p].s2);
    }
    return ok;
  };
  const auto *bytes = reinterpret_cast<const uint8_t *>(w.data());
  std::vector<cf> out(kBank);
  BankPaths floats(bytes, kBank);
  floats.fetch(1, 12, 1024, out.data());
  CHECK(std::equal(out.begin(), out.begin() + 1024, path[1].begin() + 12));
  floats.fetch(0, 0, kBank, out.data());
  CHECK(out == path[0]);
  CHECK(read_right(floats));
#if defined(__aarch64__)
  BankPaths ints(bytes, kBank);
  ints.fetch(0, 0, 1048, out.data());  // (as the combiner's look for the time offset does, ahead of the blocks)
  std::vector<int16_t> x[4];
  for (auto &v : x) v.resize(kBank);
  for (size_t at = 0; at < kBank; at += Combiner::kBlock)
    ints.fetch(at, Combiner::kBlock, &x[0][at], &x[1][at], &x[2][at], &x[3][at]);
  bool same = true;
  for (size_t i = 0; i < kBank; i++)
    same = same && cf(x[0][i], x[1][i]) == path[0][i] && cf(x[2][i], x[3][i]) == path[1][i];
  CHECK(same);
  CHECK(read_right(ints));
#endif
}

// Combining in 16-bit floats (an arm64 core that has them) makes the stream combining in 32-bit floats makes, but for
// the rounding. The samples' own is 66 dB or more under the stream in every block here; the rest of a difference is
// the weights': on a clean path the noise is what is left between two large sums, so their rounding moves its SNR
// (by 0.06 dB at 24 dB) and with it the weights by 1 part in 500, 50 dB under the stream. Of strong paths, weak ones, paths that jump
// up and down 40 dB (each block is counted in a unit of its own), a carrier past the ADC's range, and with one path or
// both silent; the paths in step and apart either way; calls of a bank and of less; across a cut(); and with every
// fifth call made the 32-bit way, as the radio's are when something wants the paths laid out.
static void combining_in_16_bit_floats_makes_the_32_bit_stream() {
#if defined(__aarch64__)
  if (!half::cpu_has_fp16()) {
    std::printf("combining in 16-bit floats: not tested, this core has none\n");
    return;
  }
  const auto jumps = [](size_t i) { return i / 3000 % 3 ? 10.f : 1000.f; };
  const auto flat = [](float v) { return [v](size_t) { return v; }; };
  struct Case {
    const char *name;
    int lead;
    Amp a, b;
    bool silent_a, silent_b;
    double typical, worst;  // the difference, dB under the stream, at the least: the middle block's, and any block's
  };
  const Case cases[] = {{"strong", 0, nullptr, nullptr, false, false, 45, 35},
                        {"B ahead", 5, nullptr, nullptr, false, false, 45, 35},
                        {"A ahead", -2, nullptr, nullptr, false, false, 45, 35},
                        {"weak", 0, flat(40), flat(30), false, false, 55, 25},
                        {"jumping", 0, jumps, flat(200), false, false, 55, 20},
                        {"past the range", 0, flat(3000), flat(2500), false, false, 60, 35},
                        {"B silent", 0, nullptr, nullptr, false, true, 60, 35},
                        {"both silent", 0, nullptr, nullptr, true, true, 0, 0}};
  static constexpr size_t kSizes[] = {kBank, kBank, 5000, 8, 1000, 1032, kBank, 16, 2048};
  for (const Case &k : cases) {
    TwoPaths t = two_paths(kVerdict + 40 * kBank, k.lead, false, 60 + k.lead, k.a, k.b);
    if (k.silent_a) std::fill(t.a.begin(), t.a.end(), cf{});
    if (k.silent_b) std::fill(t.b.begin(), t.b.end(), cf{});
    const std::vector<uint64_t> w = words_of(t.a, t.b);
    Combiner c32(40e6), c16(40e6), turns(40e6);
    std::vector<cf> x(kBank), y(kBank);
    std::vector<uint16_t> r(kBank), i(kBank);
    std::vector<double> under, under_turns;
    bool finite = true;
    size_t call = 0;
    for (size_t at = 0; at + kBank <= w.size(); call++) {
      const size_t n = at < kVerdict + kBank ? kBank : kSizes[call % std::size(kSizes)];
      if (call % 29 == 28) {
        for (Combiner *c : {&c32, &c16, &turns}) c->cut();
        at += kBank / 2;
        if (at + kBank > w.size()) break;
      }
      const auto *bytes = reinterpret_cast<const uint8_t *>(&w[at]);
      BankPaths p32(bytes, n);
      c32.process(p32, x.data(), n);
      const auto held = [&](std::vector<double> &to) {  // y against x, a block at a time
        for (size_t b = 0; b < n; b += Combiner::kBlock) {
          double e = 0, s = 0;
          for (size_t j = b; j < std::min(n, b + Combiner::kBlock); j++) {
            e += std::norm(y[j] - x[j]), s += std::norm(x[j]);
            finite = finite && std::abs(y[j]) < 1e5f;
          }
          to.push_back(e > 0 ? 10 * std::log10(s / e) : 200);
        }
      };
      const auto in_16 = [&](Combiner &c) {
        BankPaths p(bytes, n);
        c.process(p, r.data(), i.data(), n);
        for (size_t j = 0; j < n; j++) y[j] = cf(half::to32(r[j]), half::to32(i[j]));
      };
      in_16(c16);
      held(under);
      if (call % 5 == 4) {
        BankPaths p(bytes, n);
        turns.process(p, y.data(), n);
      } else {
        in_16(turns);
      }
      held(under_turns);
      at += n;
    }
    const Combiner::Stats a = c32.take_stats();
    for (auto [c, u] : {std::pair(&c16, &under), std::pair(&turns, &under_turns)}) {
      std::sort(u->begin(), u->end());
      const double middle = (*u)[u->size() / 2], worst = (*u)[0];
      const Combiner::Stats b = c->take_stats();
      const bool ok = finite && middle >= k.typical && worst >= k.worst && a.lag == b.lag &&
                      a.lag_measured == b.lag_measured && std::abs(a.snr_a_db - b.snr_a_db) < 0.2 &&
                      std::abs(a.snr_b_db - b.snr_b_db) < 0.2 && std::abs(a.b_share - b.b_share) < 0.005 &&
                      std::abs(a.coherence - b.coherence) < 0.001;
      CHECK(ok);
      if (!ok || std::getenv("KP_TEST_VERBOSE"))
        std::printf("combining in 16-bit floats, %s%s: middle block %.1f dB under the stream, worst %.1f; SNR A %.2f "
                    "(%.2f) B %.2f (%.2f), share %.4f (%.4f), lag %d (%d)\n",
                    k.name, c == &turns ? ", by turns" : "", middle, worst, b.snr_a_db, a.snr_a_db, b.snr_b_db,
                    a.snr_b_db, b.b_share, a.b_share, b.lag, a.lag);
    }
    if (!k.silent_a) CHECK(a.lag == k.lead || k.silent_b);
  }
#endif
}

// Select mode's stream of a path it has not turned is the path less its DC and nothing else done to it; that is
// the turning by 1 to the bit, but for a sample of -0, which only a path with a DC of 0 can have: a silent path of
// such samples still comes out as the turning leaves it, +0 and -0.
static void combiner_select_unturned_is_the_turned_to_the_bit() {
  Combiner c(40e6);
  c.reset(40e6, true);
  std::vector<cf> a(kBank, cf(-0.f, -0.f));
  const std::vector<cf> b(kBank, cf(0.f, 0.f));
  c.process(a.data(), b.data(), kBank);
  CHECK(a[0] == cf(0, 0) && !std::signbit(a[0].real()) && std::signbit(a[0].imag()));
  CHECK(a[kBank - 1] == cf(0, 0) && !std::signbit(a[kBank - 1].real()) && std::signbit(a[kBank - 1].imag()));
  // ... and a path with a DC line comes out less one DC over each block, nothing else done to it
  const TwoPaths t = two_paths(8 * kBank, 0, false, 77);
  Combiner d(40e6);
  d.reset(40e6, true);
  std::vector<cf> x(kBank);
  bool flat = true;
  for (size_t at = 0; at + kBank <= t.a.size(); at += kBank) {
    for (size_t i = 0; i < kBank; i++) x[i] = t.a[at + i] + cf(40, -25);
    const std::vector<cf> in = x;
    d.process(x.data(), t.b.data() + at, kBank);
    for (size_t i = 0; i < kBank; i++) {
      const cf dc = in[i - i % Combiner::kBlock] - x[i - i % Combiner::kBlock];
      flat = flat && std::abs(in[i] - x[i] - dc) < 1e-3f;
    }
  }
  CHECK(flat && d.take_stats().active == 0);
}

// kp_radio_tests --time: what the combiner costs a sample, combining and in select mode.
static void time_combiner() {
  const TwoPaths t = two_paths(128 * kBank, 0, false, 23);
  for (const bool select : {false, true}) {
    Combiner c(40e6);
    c.reset(40e6, select);
    std::vector<cf> a(kBank);
    double best = 1e9;
    for (int round = 0; round < 5; round++) {
      const auto t0 = std::chrono::steady_clock::now();
      for (size_t at = 0; at + kBank <= t.a.size(); at += kBank) {
        std::copy(t.a.begin() + at, t.a.begin() + at + kBank, a.begin());
        c.process(a.data(), t.b.data() + at, kBank);
      }
      best = std::min(best, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    }
    std::printf("combiner %-8s %.2f ns a sample (copy included), %.1f %% of a core at 40 MS/s\n",
                select ? "select" : "combine", best / t.a.size() * 1e9, best / t.a.size() * 40e6 * 100);
  }
#if defined(__aarch64__)
  // from the radio's words, as its watch has them: into 32-bit floats and into 16-bit ones
  const std::vector<uint64_t> w = words_of(t.a, t.b);
  std::vector<cf> x(kBank);
  std::vector<uint16_t> r(kBank), i(kBank);
  for (const bool in16 : {false, true}) {
    if (in16 && !half::cpu_has_fp16()) break;
    Combiner c(40e6);
    double best = 1e9;
    for (int round = 0; round < 5; round++) {
      const auto t0 = std::chrono::steady_clock::now();
      for (size_t at = 0; at + kBank <= w.size(); at += kBank) {
        BankPaths p(reinterpret_cast<const uint8_t *>(&w[at]), kBank);
        if (in16) c.process(p, r.data(), i.data(), kBank);
        else c.process(p, x.data(), kBank);
      }
      best = std::min(best, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    }
    std::printf("combiner combine, words to %s floats %.2f ns a sample, %.1f %% of a core at 40 MS/s\n",
                in16 ? "16-bit" : "32-bit", best / w.size() * 1e9, best / w.size() * 40e6 * 100);
  }
#endif
}

// ------------------------------------------------------------------------------------------ DecoderHelps
// The table itself: no two rows with one name or one flag.
static void decoder_helps_one_row_each() {
  for (const DecoderHelp &a : kDecoderHelps)
    for (const DecoderHelp &b : kDecoderHelps)
      if (&a != &b) CHECK(std::string_view(a.name) != b.name && a.flag != b.flag);
}

// All on to begin with (as DecoderOpts has them), whatever the options they are filled into had.
static void decoder_helps_start_on() {
  const DecoderHelps h;
  DecoderOpts o;
  for (const DecoderHelp &r : kDecoderHelps) o.*r.flag = false;
  h.fill(o);
  for (const DecoderHelp &r : kDecoderHelps) CHECK(o.*r.flag && DecoderOpts{}.*r.flag);
}

// Each name turns its own flag off and on again, and no other; fill() leaves the options that are not helps alone.
static void decoder_helps_by_name() {
  for (const DecoderHelp &r : kDecoderHelps) {
    DecoderHelps h;
    CHECK(DecoderHelps::known(r.name));
    CHECK(h.set(r.name, false));
    DecoderOpts o;
    o.width = 360;
    o.colour = false;
    h.fill(o);
    for (const DecoderHelp &other : kDecoderHelps) CHECK(o.*other.flag == (&other != &r));
    CHECK(o.width == 360 && !o.colour);
    CHECK(h.set(r.name, true));
    h.fill(o);
    for (const DecoderHelp &other : kDecoderHelps) CHECK(o.*other.flag);
  }
}

// The radio's other switches and near misses are not helps, and setting one changes nothing.
static void decoder_helps_not_by_other_names() {
  for (const char *name : {"KP_CONCEAL", "KP_FAST_CPUS", "KP_FRONT_BUFFER", "WSDR_WEDGE_US", "", "KP_LEVEL",
                           "KP_LEVELSX", "kp_levels", " KP_HOLD"}) {
    DecoderHelps h;
    CHECK(!DecoderHelps::known(name));
    CHECK(!h.set(name, false));
    DecoderOpts o;
    h.fill(o);
    for (const DecoderHelp &r : kDecoderHelps) CHECK(o.*r.flag);
  }
}

int main(int argc, char **argv) {
  if (argc > 1 && std::strcmp(argv[1], "--time") == 0) {
    time_combiner();
    return 0;
  }
  hdz_gain_follows_the_level();
  gain_of_an_hdzero_watch();
  hdz_level_sums_a_stretch();
  decoder_helps_one_row_each();
  decoder_helps_start_on();
  decoder_helps_by_name();
  decoder_helps_not_by_other_names();
  combiner_starts_with_no_offset();
  combiner_measures_the_offset();
  combiner_flat_picture_keeps_what_it_has();
  combiner_keeps_a_measured_offset_per_rate();
  combiner_first_verdict_is_not_held_to_the_start();
  combiner_on_a_weak_signal_uses_the_path_with_the_carrier();
  weak_reading_reads_a_carrier_under_heavy_tailed_noise();
  combiner_select_takes_the_cleaner_path();
  combiner_select_lines_the_paths_up();
  combiner_select_is_kept_over_a_reset();
  combiner_fetching_its_paths_makes_the_same_stream();
  a_banks_words_as_its_two_paths();
  combining_in_16_bit_floats_makes_the_32_bit_stream();
  combiner_select_unturned_is_the_turned_to_the_bit();
  banks_in_their_order();
  a_banks_holes_in_runs();
  noise_in_a_banks_holes_is_as_strong_as_the_rest();
  steps_settle_then_capture();
  steps_start_over_after_a_gap_but_not_for_ever();
  fallback_restarts();
  fallback_restarts_spread_out();
  fallback_only_from_40();
  fallback_lost_blocks();
  fallback_lost_blocks_slowly();
  fallback_poll_cadence();
  fallback_cleared();
  fallback_disabled_by_a_wedge_at_20();
  fallback_when_40_never_streams();
  fallback_not_held_after_giving_up();
  no_fallback_for_a_watch_that_may_not();
  late_busy_counts_the_current_watch();
  late_busy_leaves_out_a_streams_first_moments();
  late_busy_goes_when_the_stream_stops();
  late_busy_starts_over_at_a_fallback();
  late_busy_leaves_out_what_the_link_lost_by_itself();
  gate_hides_the_frames_after_a_gap();
  gate_hides_at_most_so_often();
  gate_switched_off_and_reset();
  gate_hides_the_strips_of_hidden_frames();
  gate_offers_the_keeper_only_pictures_shown();
  queue_in_order();
  queue_full_loses_the_oldest_and_keeps_its_gap();
  queue_full_carries_the_lost_samples_on();
  queue_buffers_go_round();
  queue_pop_gives_up_when_told_to_stop();
  queue_try_push_leaves_the_newest_out();
  recording_packs_both_paths_then_its_json();
  recording_without_its_seq();
  recording_leaves_out_what_the_queue_has_no_room_for();
  recording_requests_wait_and_close_cuts_short();
  a_capture_packs_losslessly_and_reads_back();
  repair_where_the_blind_spot_is_in_the_picture();
  repair_each_path_by_its_own_stage();
  repair_starts_afresh_with_a_new_stream();
  repair_says_what_it_finds();
  std::fprintf(stderr, "kp_radio_tests: %d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
