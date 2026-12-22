// fpvDROID radio: an analog watch's blocks on their way from thread to thread (analog_watch.h): its banks, the antennas
// made one stream, from the DSP thread to the demod thread, and what that makes of them on to the decode thread.
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <utility>

#include "bank_holes.h"
#include "demodulated.h"
#include "iq_block.h"
#include "thread_queue.h"

namespace kp {

struct DemodBank {
  IqBlock iq;            // the stream, at the rate it came
  size_t outputs = 0;    // so many samples of discriminator output it makes (FrontEnd::outputs)
  StreamCut cut;         // the stream before it
  BankHoles holes;       // its quarters lost on the way
  double t_sampled = 0;  // when its last sample was taken (steady clock, s; 0: not known)
};
inline size_t outputs(const DemodBank &b) { return b.outputs; }
inline size_t outputs(const Demodulated &b) { return b.d.size(); }

// Blocks of the stream from one thread to the next, and their buffers round again (blank(), recycle()). A reader that
// falls behind loses the oldest: its samples, and those lost before it, are then lost before the block after it
// (StreamCut::lose). That is not a hole for FrameGate to hide: a decoder that falls behind loses blocks many times a
// second (a hot phone, a weak signal), and hiding a frame for each would freeze the picture.
//
// How much may wait is said in samples of discriminator output (20 MS/s, whatever the stream's rate): a bank is
// 0.2 ms at 40 MS/s and 0.41 at 20, and by the bank a picture was twice as late at 20. As a rule kLate, 26 ms. But a
// backlog that is a passing one (Backlog) is given time: Android stops the app's threads for some tens of ms now and
// then, or has them on the slow cores (a touch, a moment out of the app), and with room for 13 ms ahead of the demod
// thread 122 and 224 banks were lost to that within a minute (LG G7). So
//  - the queue to the demod thread then takes kPassing, 105 ms, as much as waits for the DSP thread (Radio::_qcap);
//  - the demod thread waits for the decoder (wait_for_room) while the backlog is passing, and what comes meanwhile
//    waits for itself: the threads ahead of the decoder are through what has waited long before it is, and 101 blocks
//    were lost there to one touch.
// A thread too slow for the stream is not waited for: its picture would be 105 ms late for as long as it is, and as many
// blocks lost.
template <class Block>
class AnalogQueue {
public:
  static constexpr size_t kLate = size_t{1} << 19, kPassing = size_t{1} << 21;
  static constexpr size_t kPool = 128;  // blocks kept for their buffers

  // a_block: how many samples of discriminator output one is. passing: what may wait of a passing backlog.
  explicit AnalogQueue(size_t a_block, size_t passing = kLate)
      : _late(kLate / a_block), _passing(passing / a_block), _q(_passing) {}

  // Writer: a block to fill, with the buffers of an earlier one where there is one (and whatever that had in them).
  Block blank() { return _pool.take(); }
  // Writer.
  void push(Block &&b) {
    const bool room = _passing > _late && Backlog::Clock::now() < _backlog.passing_until(behind());
    _q.push(
        std::move(b),
        [this](Block &gone, Block &next) {
          next.cut.lose(gone.cut, outputs(gone));
          recycle(std::move(gone));
        },
        room ? _passing : _late);
  }
  // Writer, ahead of a push(): a full queue is given the time to get room while its backlog is a passing one.
  void wait_for_room(const std::atomic<bool> &stop) { _q.wait_for_room(_backlog.passing_until(behind()), stop); }
  // Reader: the oldest block, waiting up to wait_ms for one (or for wake() with stop set). False: none.
  bool pop(Block &out, int wait_ms, const std::atomic<bool> &stop) { return _q.pop(out, wait_ms, stop); }
  // Reader: a block it is done with, for blank().
  void recycle(Block &&b) { _pool.give(std::move(b)); }
  // A pop() or a wait_for_room() that is waiting looks at `stop` again.
  void wake() { _q.wake(); }
  size_t size() const { return _q.size(); }          // blocks waiting
  uint64_t dropped() const { return _q.dropped(); }  // blocks lost to a full queue

private:
  bool behind() const { return _q.size() >= _late / 2; }
  size_t _late, _passing;  // blocks
  ThreadQueue<Block> _q;
  Backlog _backlog;  // the writer's
  Pool<Block> _pool{kPool};
};

}  // namespace kp
