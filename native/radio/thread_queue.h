// fpvDROID radio: work on its way from one of the radio's threads to the next, and the buffers that go round with it.
#pragma once
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <utility>
#include <vector>

namespace kp {

// A queue of at most `cap` entries from one thread to another. push() never waits: a reader that falls behind loses
// the oldest entry; try_push() loses the newest instead. push_waiting() is for a writer that must lose none. pop()
// waits a while for an entry, or for wake() with the caller's stop flag set.
template <class T>
class ThreadQueue {
public:
  explicit ThreadQueue(size_t cap) : _cap(cap) {}

  // Full, the oldest entry goes to make room. lost(oldest, next) is told first, under the queue's lock, with the entry
  // that now follows it (v itself when nothing else is queued): to keep the lost one's buffer, and to mark the hole.
  template <class Lost>
  void push(T &&v, Lost &&lost) {
    push(std::move(v), std::forward<Lost>(lost), _cap);
  }
  // ... with room for only `most` this time (at most cap): of more than that, as many go.
  template <class Lost>
  void push(T &&v, Lost &&lost, size_t most) {
    {
      std::lock_guard<std::mutex> l(_m);
      while (!_q.empty() && _q.size() >= most) {
        T oldest = std::move(_q.front());
        _q.pop_front();
        _dropped++;
        lost(oldest, _q.empty() ? v : _q.front());
      }
      _q.push_back(std::move(v));
    }
    _cv.notify_one();
  }
  // push(), but v is first offered to the newest entry still queued: merge(newest, v) true means that one took v in,
  // and v is not queued (its buffer is then merge's to keep, as the lost entry's is lost's: both are called under the
  // queue's lock). For work that can join what is ahead of it (a frame's strips, when the reader is behind).
  template <class Merge, class Lost>
  void push_merging(T &&v, Merge &&merge, Lost &&lost) {
    {
      std::lock_guard<std::mutex> l(_m);
      if (!_q.empty() && merge(_q.back(), v)) return;
    }
    push(std::move(v), std::forward<Lost>(lost));
  }
  // Full, v is not taken (it stays the caller's, to keep its buffer) and false: the newest is lost, and the writer
  // never waits. A queue of no entries at all is always full.
  bool try_push(T &v) {
    {
      std::lock_guard<std::mutex> l(_m);
      if (_q.size() >= _cap) return false;
      _q.push_back(std::move(v));
    }
    _cv.notify_one();
    return true;
  }
  // Full, the writer waits for the reader to make room.
  void push_waiting(T &&v) {
    {
      std::unique_lock<std::mutex> l(_m);
      _room.wait(l, [&] { return _q.size() < _cap; });
      _q.push_back(std::move(v));
    }
    _cv.notify_one();
  }
  // The writer waits until there is room for one more, but not past `until` (nor after wake() with stop set).
  void wait_for_room(std::chrono::steady_clock::time_point until, const std::atomic<bool> &stop) {
    std::unique_lock<std::mutex> l(_m);
    _room.wait_until(l, until, [&] { return _q.size() < _cap || stop; });
  }
  // The oldest entry, waiting up to wait_ms for one (or for wake() with stop set). False: none.
  bool pop(T &out, int wait_ms, const std::atomic<bool> &stop) {
    {
      std::unique_lock<std::mutex> l(_m);
      _cv.wait_for(l, std::chrono::milliseconds(wait_ms), [&] { return !_q.empty() || stop; });
      if (_q.empty()) return false;
      out = std::move(_q.front());
      _q.pop_front();
    }
    _room.notify_one();
    return true;
  }
  // A pop() or a wait_for_room() that is waiting looks at its stop flag again. (Through the lock: one between its look
  // at the flag and its wait is not missed.)
  void wake() {
    { std::lock_guard<std::mutex> l(_m); }
    _cv.notify_all();
    _room.notify_all();
  }
  void clear() {
    std::lock_guard<std::mutex> l(_m);
    _q.clear();
  }
  size_t size() const {
    std::lock_guard<std::mutex> l(_m);
    return _q.size();
  }
  uint64_t dropped() const { return _dropped; }  // entries lost to a full queue since reset_dropped()
  void reset_dropped() { _dropped = 0; }

private:
  const size_t _cap;
  mutable std::mutex _m;
  std::condition_variable _cv, _room;  // an entry to pop; room to push
  std::deque<T> _q;
  std::atomic<uint64_t> _dropped{0};
};

// How much may wait in a queue whose reader falls behind, said in samples at 20 MS/s, whatever the stream's rate: a bank is
// 0.2 ms at 40 MS/s and 0.41 at 20, and by the bank a picture was twice as late at 20. Is what waits passing (a stall, a
// spell on the slow cores: the reader catches up, and nothing need be lost) or there to stay (a reader too slow for the
// stream, by which waiting only makes the picture late)?
//  - It passes for kPassing after the queue last had few waiting (under half of kMostLate), for kFew on end: then `most`
//    may wait. (For a moment it has few whenever the stream pauses, as for a USB thread 15 ms late: taken for caught up
//    then, a decoder 1.15 times too slow had the picture 80 ms behind for 26.)
//  - After that kMostLate, 26 ms, enough for a reader that shares its core with another thread, 8 ms away in every 24.
//  - But where the queue has not been nearly empty for kFew either, its backlog stands: it is no help against anything, a
//    full queue having no room for a stall, and the picture is late by it for as long as the reader is too slow. Then
//    kMostStanding, 4 ms, until the queue has been nearly empty again and again for kClear.
// Modelled in small steps (2026-12-23), a decoder 1.15 times too slow: 26.4 ms late -> 4.2, as many blocks lost (16 %);
// with nothing but kMostStanding after kPassing, the reader that shares its core lost 15 % of its blocks, now none.
// For the queue's one writer.
class Backlog {
public:
  using Clock = std::chrono::steady_clock;
  static constexpr std::chrono::milliseconds kPassing{1000}, kFew{100}, kClear{500};
  static constexpr size_t kMostStanding = 80000, kMostLate = size_t{1} << 19, kMostPassing = size_t{1} << 21;
  // n samples of a stream at fs, as what waits is said here.
  static constexpr size_t samples(size_t n, double fs) { return static_cast<size_t>(static_cast<double>(n) * 20e6 / fs); }
  // So much waits for a reader that has fallen behind: 2 ms, where one that keeps up finds a block or two.
  static constexpr bool behind(size_t waiting) { return waiting > kMostStanding / 2; }
  // most: what may wait of a backlog that passes.
  explicit Backlog(size_t most = kMostPassing) : _most(most) {}
  // The stream begins anew (another channel, a step of a scan, a fault): what waits is taken for passing for kPassing. A
  // scan's or a sweep's step is over sooner, and so has all the room there is for the banks that come while the radio works
  // on the step before. (Without this those were lost and taken again: with a transmitter in every step, and the times of
  // an LG G7's slow core, kp_sim's scan of 6.1 s took 8.3.)
  void restart(Clock::time_point now) {
    _stands = false;
    _few = _empty = now;
    _many = _filled = {};
  }
  // The writer is about to add to a queue in which `waiting` wait: how many may.
  size_t room(size_t waiting, Clock::time_point now) {
    look(waiting, now);
    return _stands ? kMostStanding : now < _few + kPassing ? _most : kMostLate;
  }
  // ... until when what waits is taken for passing.
  Clock::time_point passing_until(size_t waiting, Clock::time_point now) {
    look(waiting, now);
    return _stands ? now : _few + kPassing;
  }

private:
  void look(size_t waiting, Clock::time_point now) {
    if (!behind(waiting)) _empty = now;
    if (now - _empty > kFew) _filled = now;
    if (_stands) {
      if (now - _filled > kClear) _stands = false, _many = now;
      return;
    }
    if (waiting >= kMostLate / 2) _many = now;
    else if (now - _many > kFew) _few = now;
    _stands = now >= _few + kPassing && _filled == now;
  }

  const size_t _most;
  bool _stands = false;
  Clock::time_point _many{}, _few{};      // when many last waited, and when few had for kFew
  Clock::time_point _empty{}, _filled{};  // when it was last nearly empty, and when it had not been for kFew
};

// Buffers that go round: what a queue's reader is done with (give) is what its writer fills next (take), so that
// nothing is allocated once the threads are in step. At most `cap` are kept. Any thread.
template <class Buffer>
class Pool {
public:
  explicit Pool(size_t cap) : _cap(cap) {}
  // A buffer given back earlier, as it was left (its size too); a new, empty one when there is none.
  Buffer take() {
    std::lock_guard<std::mutex> l(_m);
    if (_free.empty()) return Buffer();
    Buffer b = std::move(_free.back());
    _free.pop_back();
    return b;
  }
  void give(Buffer &&b) {
    std::lock_guard<std::mutex> l(_m);
    if (_free.size() < _cap) _free.push_back(std::move(b));
  }

private:
  const size_t _cap;
  std::mutex _m;
  std::vector<Buffer> _free;
};

}  // namespace kp
