// fpvDROID radio: a watch's banks on their way from the DSP thread, which has made one stream of the antennas, to the
// demod thread, which puts that through the discriminator (Radio::demod_loop).
//
// Two threads for the two, because one core does not do both: on an LG G7 at 40 MS/s combining both antennas takes
// 27 % of a fast core and demodulating 14 to 20, but 43 to 54 while a weak signal's carrier is followed
// (carrier_track.h), and in a long fade the thread that did all of it fell up to 0.6 s behind.
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>

#include "bank_holes.h"
#include "iq_block.h"
#include "thread_queue.h"
#include "video.h"

namespace kp {

struct DemodBank {
  std::shared_ptr<FrontEnd> fe;  // the front end it is for
  IqBlock iq;                    // the stream, at the rate it came
  size_t outputs = 0;            // so many samples of discriminator output it makes
  uint64_t lost = 0;             // as DemodBlock's: samples of discriminator output lost before it ...
  bool gap = false;              // ... or a hole the decoder cannot run on over
  BankHoles holes;               // the bank's quarters lost on the way
  double t_sampled = 0;          // when its last sample was taken (steady clock, s; 0: not known)
};

// The DSP thread push()es, the demod thread pop()s. One that falls behind loses the oldest bank, as a decoder that does
// loses a block (DecodeQueue): its samples are lost before the bank after it.
class DemodQueue {
public:
  // Banks: 100 ms at 40 MS/s, as many as wait for the DSP thread (Radio::_qcap). Android stops the app's threads for
  // some tens of ms now and then (a touch, another app in front), and with room for 13 ms 122 and 224 banks were lost
  // to that within a minute (LG G7).
  static constexpr size_t kCap = 512;
  // But no more than this many (26 ms) with a backlog that is there to stay (Backlog): a phone too slow for a weak
  // signal's carrier would have its picture 100 ms late for as long as that is weak, and lose as many.
  static constexpr size_t kShort = 128;
  static constexpr size_t kPool = 128;  // buffers kept for reuse

  // DSP thread: the stream of a bank is in iq, which gets the buffers of an earlier one for it.
  void push(DemodBank &&b, IqBlock &iq) {
    b.iq = _pool.take();
    std::swap(b.iq, iq);
    const bool passing = Backlog::Clock::now() < _backlog.passing_until(_q.size() >= kShort / 2);
    _q.push(
        std::move(b),
        [this](DemodBank &dropped, DemodBank &next) {
          if (dropped.fe == next.fe) next.lost += dropped.lost + dropped.outputs;
          next.gap |= dropped.gap;
          _pool.give(std::move(dropped.iq));
        },
        passing ? kCap : kShort);
  }
  // Demod thread: the oldest bank, waiting up to wait_ms for one (or for wake() with stop set). False: none.
  bool pop(DemodBank &out, int wait_ms, const std::atomic<bool> &stop) { return _q.pop(out, wait_ms, stop); }
  // Demod thread: a bank's buffers, for push().
  void recycle(DemodBank &&b) { _pool.give(std::move(b.iq)); }
  void wake() { _q.wake(); }
  void clear() { _q.clear(); }
  uint64_t dropped() const { return _q.dropped(); }  // banks lost to a full queue since reset_dropped()
  void reset_dropped() { _q.reset_dropped(); }

private:
  ThreadQueue<DemodBank> _q{kCap};
  Backlog _backlog;  // the DSP thread's: push()
  Pool<IqBlock> _pool{kPool};
};

}  // namespace kp
