// kp_queue_tests: the queues between the radio's threads (ctest: "queue"): what a full one loses and says of it, whom its
// writer waits for, and how much waits for a reader that falls behind (radio/analog_queue.h, Backlog in
// radio/thread_queue.h). Plain checks, as in radio_tests.cpp.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <functional>
#include <thread>
#include <utility>
#include <vector>

#include "analog_queue.h"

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

// The queue to the decoder, of blocks as a bank makes them at 40 MS/s: so many wait.
constexpr size_t kBlock = 4096, kWait = Backlog::kMostLate / kBlock;
using BlockQueue = AnalogQueue<Demodulated>;

static Demodulated block(BlockQueue &q, float tag, bool gap = false) {
  Demodulated b = q.blank();
  b.d.assign(4, tag);
  b.cut = {.lost = 0, .gap = gap};
  return b;
}

static void queue_in_order() {
  BlockQueue q(kBlock);
  const std::atomic<bool> stop{false};
  Demodulated b;
  CHECK(!q.pop(b, 1, stop));
  q.push(block(q, 1));
  q.push(block(q, 2, true));
  CHECK(q.pop(b, 1, stop) && b.d[0] == 1 && !b.cut.gap);
  CHECK(q.pop(b, 1, stop) && b.d[0] == 2 && b.cut.gap);
  CHECK(!q.pop(b, 1, stop) && q.dropped() == 0);
}

// A full queue loses its oldest block. Its samples, and those lost before it, are lost before the block after it, for
// the decoder to run on over, and a gap it had is that one's.
static void queue_full_loses_the_oldest_and_says_so() {
  BlockQueue q(kBlock);
  const std::atomic<bool> stop{false};
  Demodulated b = block(q, 0, true);  // the stream had a hole before this one, and a bank lost
  b.cut.lost = 7;
  q.push(std::move(b));
  for (size_t i = 1; i <= kWait; i++) q.push(block(q, static_cast<float>(i)));
  CHECK(q.dropped() == 1);
  CHECK(q.pop(b, 1, stop) && b.d[0] == 1 && b.cut.gap && b.cut.lost == 7 + 4);
  CHECK(q.pop(b, 1, stop) && b.d[0] == 2 && !b.cut.gap && b.cut.lost == 0);
  // (two places were free: the rest of these each lose one)
  for (size_t i = 0; i < kWait; i++) q.push(block(q, 100));
  CHECK(q.dropped() == 1 + kWait - 2);
  CHECK(q.pop(b, 1, stop) && !b.cut.gap && b.cut.lost == 4 * (kWait - 2));
}

// What may wait is a time, whatever the stream's rate: of a bank at 20 MS/s, which makes twice as much output, half as
// many. (Counted in banks, a picture that was late was twice as late at 20: 53 ms, where at 40 it was 26.)
static void queue_waits_as_long_at_either_rate() {
  CHECK(Backlog::samples(8192, 40e6) == 4096 && Backlog::samples(8192, 20e6) == 8192 && Backlog::samples(8192, 5e6) == 32768);
  for (const size_t a_block : {kBlock, 2 * kBlock}) {
    BlockQueue q(a_block);
    for (size_t i = 0; i < 2 * kWait; i++) {
      Demodulated b = q.blank();
      b.d.assign(a_block, 0.f);
      q.push(std::move(b));
    }
    const std::atomic<bool> stop{false};
    size_t waiting = 0;
    for (Demodulated b; q.pop(b, 0, stop);) waiting += b.d.size();
    CHECK(waiting == Backlog::kMostLate && q.dropped() == 2 * kWait - Backlog::kMostLate / a_block);
  }
}

// A decoder that is behind for a moment loses nothing: the writer waits for it while it catches up
// (AnalogQueue::wait_for_room). One that is too slow is waited for no longer than Backlog::kPassing, for all that it
// goes on taking blocks, and loses the oldest from then on, the writer at its own pace again.
static void queue_waits_for_a_decoder_that_catches_up() {
  using Clock = Backlog::Clock;
  using Ms = std::chrono::milliseconds;
  std::atomic<bool> stop{false};
  {
    BlockQueue q(kBlock);
    size_t had = 0;
    std::thread reader([&] {  // (comes 20 ms late, and is through three times the queue in some 20 ms more)
      std::this_thread::sleep_for(Ms(20));
      for (Demodulated b; had < 3 * kWait && q.pop(b, 1000, stop); had++)
        if (had % 16 == 0) std::this_thread::sleep_for(Ms(1));
    });
    for (size_t i = 0; i < 3 * kWait; i++) q.wait_for_room(stop), q.push(block(q, static_cast<float>(i)));
    reader.join();
    CHECK(q.dropped() == 0 && had == 3 * kWait);
  }
  {
    BlockQueue q(kBlock);  // (blocks ten times as fast as they are taken)
    std::thread reader([&] {
      for (Demodulated b; !stop;)
        if (q.pop(b, 10, stop)) std::this_thread::sleep_for(Ms(2));
    });
    Clock::duration waited{};
    const auto t0 = Clock::now();
    for (auto now = t0; now - t0 < Backlog::kPassing + Ms(600); now = Clock::now()) {
      q.wait_for_room(stop);
      if (now - t0 > Backlog::kPassing + Ms(200)) waited += Clock::now() - now;
      q.push(block(q, 1));
      std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    stop = true;
    q.wake();
    reader.join();
    CHECK(q.dropped() > kWait && waited < Ms(100));
    stop = false;
  }
  // told to stop while it waits, it does not wait to the end
  BlockQueue full(kBlock);
  for (size_t i = 0; i < kWait; i++) full.wait_for_room(stop), full.push(block(full, 0));
  std::thread closer([&] {
    std::this_thread::sleep_for(Ms(50));
    stop = true;
    full.wake();
  });
  const auto t1 = Clock::now();
  full.wait_for_room(stop);
  const auto took = Clock::now() - t1;
  closer.join();
  CHECK(took >= Ms(30) && took < Backlog::kPassing / 2);
}

static void queue_buffers_go_round() {
  BlockQueue q(kBlock);
  const std::atomic<bool> stop{false};
  Demodulated b = q.blank();
  b.d.reserve(5000);
  q.push(std::move(b));
  Demodulated got;
  CHECK(q.pop(got, 1, stop));
  const float *was = got.d.data();
  q.recycle(std::move(got));
  const Demodulated again = q.blank();
  CHECK(again.d.data() == was && again.d.capacity() >= 5000);
  CHECK(q.blank().d.capacity() == 0);
}

// The queue to the demod thread takes four times as much of a backlog that passes, and what a thread that is behind for
// good has there is cut short (Backlog::kMostStanding): what goes is told of as lost before the bank that is then the first.
static void queue_nobody_catches_up_with_is_cut_short() {
  const std::atomic<bool> stop{false};
  AnalogQueue<DemodBank> q(kBlock, Backlog::kMostPassing);
  size_t n = 0;
  const auto push = [&] { q.push({.iq = {}, .outputs = 4, .cut = {}, .holes = {}, .t_sampled = double(n++)}); };
  while (n < 3 * kWait) push();
  CHECK(q.dropped() == 0);
  std::this_thread::sleep_for(Backlog::kPassing + std::chrono::milliseconds(50));
  push();
  const size_t gone = 3 * kWait + 1 - Backlog::kMostStanding / kBlock;
  DemodBank got;
  CHECK(q.dropped() == gone && q.pop(got, 1, stop));
  CHECK(got.t_sampled == double(gone) && got.cut.lost == 4 * gone && !got.cut.gap);
}

// A queue under Backlog's rule in made-up time, a block of 40 MS/s at a time: its reader takes `load` of a block's time over
// each, and is away while away(ms) says so. From `from_ms` on: how late the latest block was taken, ms, and the share lost.
struct Backed {
  double late_ms = 0, lost = 0;
};
static Backed backed_up(double ms, double from_ms, const std::function<double(double)> &load,
                        const std::function<bool(double)> &away) {
  constexpr double kBlockMs = kBlock / 20e3, kStep = kBlockMs / 20;
  Backlog backlog;
  std::deque<double> q;
  Backed b;
  double in_hand = -1, left = 0;  // the block the reader has, and what is left to do of it
  size_t lost = 0, blocks = 0;
  for (double t = 0, next = 0; t < ms; t += kStep) {
    if (t >= next) {
      const Backlog::Clock::time_point now{std::chrono::microseconds(static_cast<int64_t>((t + 1e4) * 1e3))};
      for (const size_t most = backlog.room(q.size() * kBlock, now) / kBlock; q.size() >= most; q.pop_front()) lost += t > from_ms;
      q.push_back(t);
      next += kBlockMs, blocks += t > from_ms;
    }
    if (away(t)) continue;
    if (in_hand < 0 && !q.empty()) in_hand = q.front(), left = load(t) * kBlockMs, q.pop_front();
    if (in_hand >= 0 && (left -= kStep) < kStep / 2) {
      if (t > from_ms) b.late_ms = std::max(b.late_ms, t - in_hand);
      in_hand = -1;
    }
  }
  b.lost = static_cast<double>(lost) / static_cast<double>(blocks);
  return b;
}

// A reader too slow for good is 4 ms late, not 26: what waits is no help to it. It loses the blocks it has no time for and no
// more. One with time to spare loses nothing, though it is away for a while again and again (a core shared, 8 ms in every
// 24; a stall of 60 ms in every 700), or was too slow until a second ago.
static void a_backlog_that_stands_is_kept_short() {
  const auto here = [](double) { return false; };
  const auto away = [](double ms, double every) { return [=](double t) { return std::fmod(t, every) < ms; }; };
  struct Case {
    const char *what;
    std::function<double(double)> load;
    std::function<bool(double)> away;
    double late_ms, lost;  // at most, and about
  };
  const auto always = [](double load) { return [=](double) { return load; }; };
  for (const Case &c : {Case{"1.15 times too slow", always(1.15), here, 4.5, 1 - 1 / 1.15},
                        Case{"1.5 times too slow", always(1.5), here, 4.5, 1 - 1 / 1.5},
                        Case{"away 8 ms in every 24", always(0.55), away(8, 24), 9, 0},
                        Case{"away 60 ms in every 700", always(0.64), away(60, 700), 62, 0},
                        Case{"too slow until 1 s before", [](double t) { return t < 3000 ? 1.3 : 0.55; }, away(8, 24), 9, 0}}) {
    const Backed b = backed_up(8000, 4000, c.load, c.away);
    const bool ok = b.late_ms < c.late_ms && std::fabs(b.lost - c.lost) < 0.01;
    CHECK(ok);
    if (!ok) std::fprintf(stderr, "  %s: %.1f ms late, %.1f %% lost\n", c.what, b.late_ms, b.lost * 100);
  }
}

// A scan's steps, 190 ms each, each a run of the stream: the first 100 ms of a step's banks come while the radio works on the
// step before, then it catches up. All of them have room, in every step; a watch on the same reader has not.
static void a_scans_steps_have_all_the_room() {
  const auto least_room = [](bool runs) {
    Backlog backlog;
    size_t least = Backlog::kMostPassing;
    for (int ms = 0; ms < 5000; ms++) {
      const Backlog::Clock::time_point now{std::chrono::milliseconds(10000 + ms)};
      const int in_step = ms % 190;
      if (in_step == 0 && (runs || ms == 0)) backlog.restart(now);
      const int waits_ms = in_step < 100 ? in_step : std::max(0, 100 - 10 * (in_step - 100));
      least = std::min(least, backlog.room(static_cast<size_t>(waits_ms) * 20000, now));
    }
    return least;
  };
  CHECK(least_room(true) == Backlog::kMostPassing);
  CHECK(least_room(false) == Backlog::kMostStanding);
}

static void queue_pop_gives_up_when_told_to_stop() {
  BlockQueue q(kBlock);
  const std::atomic<bool> stop{true};
  Demodulated b;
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

int main() {
  queue_in_order();
  queue_full_loses_the_oldest_and_says_so();
  queue_waits_as_long_at_either_rate();
  queue_waits_for_a_decoder_that_catches_up();
  queue_buffers_go_round();
  queue_nobody_catches_up_with_is_cut_short();
  a_backlog_that_stands_is_kept_short();
  a_scans_steps_have_all_the_room();
  queue_pop_gives_up_when_told_to_stop();
  queue_try_push_leaves_the_newest_out();
  std::fprintf(stderr, "kp_queue_tests: %d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
