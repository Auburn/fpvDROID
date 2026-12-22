// fpvDROID radio: demodulated blocks on their way from the demod thread to the decode thread.
#pragma once
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <tuple>
#include <utility>
#include <vector>

#include "thread_queue.h"
#include "video.h"

namespace kp {

struct DemodBlock {
  std::shared_ptr<FrontEnd> fe;  // the decoder it is for
  std::vector<float> d;          // discriminator output ...
  std::vector<uint8_t> noisy;    // ... and which stretches of it are noise more than signal (FrontEnd::kMark)
  // The stream before this block: samples of discriminator output lost just before it, which the decoder runs its
  // grid on over (FrontEnd::lost: banks the adapter dropped, a block dropped here) ...
  uint64_t lost = 0;
  // ... or a hole it cannot run on over: the frames around it are torn (a restart, too many banks lost)
  bool gap = false;
  // Stretches of d itself lost on the way, which it runs on over too: the holes of a bank handed on short, as far as
  // they reach (FrontEnd::reached; a bank has two at most). Empty ones are none.
  std::array<FrontEnd::Stretch, 2> holes{};
  double t_sampled = 0;          // when its last sample was taken (steady clock, s; 0: not known)
};

// The demod thread fills blocks and push()es them, the decode thread pop()s and decodes them. A decoder that falls
// behind loses the oldest block (its samples are lost to it); the buffer of a block goes round again (blank(),
// recycle()).
class DecodeQueue {
public:
  static constexpr size_t kCap = 128;   // blocks: ~26 ms behind at 40 MS/s
  static constexpr size_t kPool = 256;  // buffers kept for reuse

  // Demod thread: a block to fill, with the buffers of an earlier one where there is one.
  DemodBlock blank() {
    DemodBlock b;
    std::tie(b.d, b.noisy) = _pool.take();
    return b;
  }
  // Demod thread. A full queue loses its oldest block. Its samples, and those lost before it, are lost before the
  // block after it, for the same decoder (DemodBlock::lost). That is not a hole for FrameGate to hide: a decoder that
  // falls behind loses blocks many times a second (a hot phone, a weak signal), and hiding a frame for each would
  // freeze the picture. A stream gap the lost block carried moves on to the block after it.
  void push(DemodBlock &&b) {
    _q.push(std::move(b), [this](DemodBlock &dropped, DemodBlock &next) {
      if (dropped.fe == next.fe) next.lost += dropped.lost + dropped.d.size();
      next.gap |= dropped.gap;
      recycle(std::move(dropped));
    });
  }
  // Demod thread, ahead of a push(): a full queue is given the time to get room, and what comes meanwhile waits for
  // the demod thread (DemodQueue: 100 ms). After a stall of all the app's threads, or a spell on the slow cores (LG
  // G7: a touch, a moment out of the app), the two ahead of the decoder are through what has waited long before it
  // is: without this 101 blocks were lost here to one touch. But a decoder too slow for the stream only gets further
  // behind: kCatchUp after the queue was last less than half full it is waited for no longer, and loses the oldest,
  // 26 ms behind.
  static constexpr std::chrono::milliseconds kCatchUp{1000};
  void wait_for_room(const std::atomic<bool> &stop) {
    if (_q.size() < kCap / 2) _roomy = std::chrono::steady_clock::now();
    _q.wait_for_room(_roomy + kCatchUp, stop);
  }
  // Decode thread: the oldest block, waiting up to wait_ms for one (or for wake() with stop set). False: none.
  bool pop(DemodBlock &out, int wait_ms, const std::atomic<bool> &stop) { return _q.pop(out, wait_ms, stop); }
  // Decode thread: a decoded block's buffers, for blank().
  void recycle(DemodBlock &&b) { _pool.give({std::move(b.d), std::move(b.noisy)}); }
  void wake() { _q.wake(); }    // a pop() that is waiting looks at `stop` again
  void clear() { _q.clear(); }  // the blocks queued go (their buffers too)
  uint64_t dropped() const { return _q.dropped(); }  // blocks lost to a full queue since reset_dropped()
  void reset_dropped() { _q.reset_dropped(); }

private:
  ThreadQueue<DemodBlock> _q{kCap};
  std::chrono::steady_clock::time_point _roomy{};  // wait_for_room(): when it was last less than half full
  Pool<std::pair<std::vector<float>, std::vector<uint8_t>>> _pool{kPool};
};

}  // namespace kp
