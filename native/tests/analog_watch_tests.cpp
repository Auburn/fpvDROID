// kp_analog_watch_tests: one analog watch's decoder as the radio runs it (radio/analog_watch.h; ctest:
// "analog_watch.*"): banks in, pictures out of its threads, and how those end. The banks are decoder_tests.h's signal
// at 20 MS/s, handed over as fast as the watch takes them (however slow the computer) or faster.
//
//   kp_analog_watch_tests              every case; exits 1 if any fails
//   kp_analog_watch_tests NAME...      those cases alone (--list: their names), as ctest runs them: an entry a case
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <thread>
#include <vector>

#include "analog_watch.h"
#include "cases.h"
#include "decoder_tests.h"

using Clock = std::chrono::steady_clock;
using Ms = std::chrono::milliseconds;

constexpr double kAbove = 1.5;  // the carrier over the stream's middle, MHz
constexpr size_t kBank = BankHoles::kBank;

// A watch of such a stream, its pictures to `sink`.
struct Watching {
  explicit Watching(FrameSink sink)
      : gate(std::move(sink)),
        watch(std::make_unique<AnalogWatch>(AnalogWatch::Setup{kFs, kAbove * 1e6, {}, false}, picture, gate,
                                            cores_back)) {}
  // Banks [from, to) of the stream x, the first cut off from the one before as `cut` says; held back while many wait,
  // or not.
  void banks(const std::vector<cf> &x, size_t from, size_t to, StreamCut cut = {}, bool held_back = true) {
    for (size_t b = from; b < to; b++) {
      std::copy_n(x.begin() + static_cast<ptrdiff_t>(b * kBank), kBank, iq.as_floats(kBank).begin());
      while (held_back && watch->queued() > 16) std::this_thread::sleep_for(std::chrono::microseconds(100));
      watch->bank(iq, std::exchange(cut, {}), {}, 0);
    }
  }
  // All of them have been decoded.
  void done() const {
    while (watch->queued() > 0) std::this_thread::sleep_for(Ms(1));
    std::this_thread::sleep_for(Ms(100));
  }

  std::atomic<PictureOpts> picture{PictureOpts{}};
  std::atomic<uint64_t> cores_back{0};
  FrameGate gate;
  IqBlock iq;
  std::unique_ptr<AnalogWatch> watch;
};

static const std::vector<cf> &stream() {  // a second of it
  static const std::vector<cf> x = on_a_carrier(moving_stripes(1.0), 30, kAbove);
  return x;
}

// Its pictures come out, nothing is lost on the way, and the status says so while it goes on.
static void pictures_come_out() {
  std::atomic<int> pictures{0};
  Watching w([&](const Frame &f) { pictures += f.finished(); });
  w.banks(stream(), 0, stream().size() / kBank);
  w.done();
  AnalogWatch::Status s = w.watch->status();
  // (the picture is told five times a second, though nothing more comes, the loads and the frame rate once)
  for (int i = 0; i < 500 && !(!s.video.acquiring && s.fps > 0 && s.load_demod > 0 && s.load_decode > 0); i++)
    std::this_thread::sleep_for(Ms(10)), s = w.watch->status();
  const bool ok = pictures > 45 && w.watch->lost() == 0 && !s.video.acquiring && s.video.lock_recent > 0.9f &&
                  s.fps > 0 && s.load_demod > 0 && s.load_decode > 0;
  CHECK(ok);
  if (shown(ok))
    std::fprintf(stderr, "  %d pictures, %llu blocks lost; %s\n", pictures.load(),
                 (unsigned long long)w.watch->lost(), s.log().c_str());
}

// It ends at once, though its demod thread may be waiting for the decoder just then: that has a picture held up on the
// screen, the queue ahead of it is full, and the backlog is one that passes, for which the demod thread waits up to a
// second (AnalogQueue::wait_for_room). (Without the wake at that queue: 0.9 s, in which the app stood still.)
static void it_ends_at_once() {
  constexpr Ms kHeldUp{200};
  std::atomic<bool> held{false};
  Watching w([&](const Frame &) {
    if (!held.exchange(true)) std::this_thread::sleep_for(kHeldUp);
  });
  for (size_t b = 0; !held && b < stream().size() / kBank; b++) {
    while (!held && w.watch->queued() > 16) std::this_thread::sleep_for(std::chrono::microseconds(100));
    w.banks(stream(), b, b + 1, {}, false);
  }
  w.banks(stream(), 0, 300, {}, false);  // (more than its decoder's queue takes)
  std::this_thread::sleep_for(Ms(50));
  const auto t0 = Clock::now();
  w.watch.reset();
  const double ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
  const bool ok = held && ms < 600;
  CHECK(ok);
  if (shown(ok)) std::fprintf(stderr, "  ended in %.0f ms\n", ms);
}

// A new watch's first picture is shown: the radio calls its first bank a gap, as it follows on from none, and there is no
// picture yet that it could tear. (It hid the first two of every watch: 33 ms more to each change of channel.)
static void the_first_picture_is_shown() {
  std::atomic<int> pictures{0};
  Watching w([&](const Frame &f) { pictures += f.finished(); });
  w.banks(stream(), 0, 600, {.lost = 0, .gap = true});
  w.done();
  const bool ok = pictures > 5 && w.gate.hidden() == 0;
  CHECK(ok);
  if (shown(ok))
    std::fprintf(stderr, "  %llu pictures hidden, %d shown\n", (unsigned long long)w.gate.hidden(), pictures.load());
}

// The frames around a gap are torn and not shown (FrameGate), and so are those around a hole longer than the decoder
// runs on over (FrontEnd::torn_by), whoever lost the samples; those around a shorter one are whole.
static void only_an_outage_tears_the_picture() {
  struct Case {
    StreamCut cut;
    bool torn;
  };
  for (const Case c : {Case{{.lost = 0, .gap = true}, true}, Case{{.lost = 3000000, .gap = false}, true},
                       Case{{.lost = 4 * kBank, .gap = false}, false}}) {
    Watching w([](const Frame &) {});
    w.banks(stream(), 0, 400);
    w.done();
    const uint64_t before = w.gate.hidden();
    w.banks(stream(), 404, 700, c.cut);
    w.done();
    const uint64_t hidden = w.gate.hidden() - before;
    const bool ok = before == 0 && hidden == (c.torn ? static_cast<uint64_t>(FrameGate::kFrames) : 0);
    CHECK(ok);
    if (shown(ok))
      std::fprintf(stderr, "  %llu samples lost, gap %d: %llu pictures hidden\n", (unsigned long long)c.cut.lost,
                   c.cut.gap, (unsigned long long)hidden);
  }
}

// Every case, in the order they are run in (cases.h; ctest has an entry for each: native/CMakeLists.txt).
static const TestCase kCases[] = {
    KP_CASE(pictures_come_out),
    KP_CASE(it_ends_at_once),
    KP_CASE(the_first_picture_is_shown),
    KP_CASE(only_an_outage_tears_the_picture),
};

int main(int argc, char **argv) {
  run_cases(kCases, argc, argv);
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
