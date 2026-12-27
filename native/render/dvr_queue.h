// One clip's decoded pictures (analog or HDZero), between the decode thread and the DVR's input worker.
#pragma once
#if defined(_WIN32) || defined(__APPLE__)
#include <semaphore>
#else
#include <semaphore.h>
#endif

#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <ctime>
#include <vector>

#include "video.h"

namespace kp {

// What wakes the reader: a semaphore, whose post is an atomic add, with a futex wake only while someone sleeps on it.
// The C++ library's own is for the systems without sem_timedwait (which run the tests alone): in Android's, libc++, a
// timed wait is no sleep until the post but short sleeps with looks between them.
class Wake {
public:
#if defined(_WIN32) || defined(__APPLE__)
  void post() { _s.release(); }
  bool taken() { return _s.try_acquire(); }
  void wait_for(std::chrono::nanoseconds left) { (void)_s.try_acquire_for(left); }

private:
  std::counting_semaphore<> _s{0};
#else
  Wake() { sem_init(&_s, 0, 0); }
  ~Wake() { sem_destroy(&_s); }
  Wake(const Wake &) = delete;
  Wake &operator=(const Wake &) = delete;
  void post() { sem_post(&_s); }
  // One post taken back, if there is one.
  bool taken() { return sem_trywait(&_s) == 0; }
  // Asleep until a post, taken back too, or until `left` has passed.
  void wait_for(std::chrono::nanoseconds left) {
    // (sem_timedwait counts on the wall clock: a jump in it makes this one sleep shorter or longer)
    timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    const long long ns = left.count() + t.tv_nsec;
    t.tv_sec += static_cast<time_t>(ns / 1000000000);
    t.tv_nsec = static_cast<long>(ns % 1000000000);
    while (sem_timedwait(&_s, &t) != 0 && errno == EINTR) {
    }
  }

private:
  sem_t _s;
#endif
};

// A ring of pictures, one writer (the decoder's PictureKeeper: keep()) and one reader (front(), release()). The
// pictures move, they are not copied: keep() swaps the decoder's finished picture for a slot's spare storage.
// Neither thread waits for the other; a full ring drops the picture (dropped).
class DvrQueue {
public:
  struct Picture {
    PictureBuffer rgbx;
    std::shared_ptr<const PictureLayer> layer;  // what lies over it (Frame::layer)
    uint64_t shown_id = 0;                      // the screen's number for it (Screen::post; 0: it has none)
    std::chrono::steady_clock::time_point kept_at;
    int64_t captured_ns = 0;  // steady clock, the picture's last line; whenever the encoder takes it
  };

  DvrQueue(int width, int height) : _width(width), _height(height) {
    for (auto &p : _slots) p.rgbx = std::make_shared<std::vector<uint8_t>>(size_t(width) * height * 4);
  }
  DvrQueue(const DvrQueue &) = delete;
  DvrQueue &operator=(const DvrQueue &) = delete;

  // The reader asleep until keep() publishes a picture or a change of standard, someone calls wake(), or `left`
  // has passed. What woke it is for the reader to look at (front(), changed): a wake that comes between its look and
  // its sleep cuts the sleep short instead of being lost. The decode thread never waits in wake() (Wake).
  void wait_for(std::chrono::nanoseconds left) {
    if (left > std::chrono::nanoseconds::zero()) _wake.wait_for(left);
    while (_wake.taken()) {  // the wakes so far are all answered by the reader's next look
    }
  }
  void wake() { _wake.post(); }

  // The decoder's finished picture (PictureKeeper), its storage swapped for the next slot's when that slot is free;
  // a picture of another size (another standard, or HDZero mode) ends the clip instead (changed).
  void keep(const Frame &f, PictureBuffer &picture, uint64_t shown_id = 0) {
    if (changed.load(std::memory_order_relaxed)) return;
    if (f.width != _width || f.height != _height) {
      changed.store(true, std::memory_order_release);
      wake();
      return;
    }
    const unsigned w = _write.load(std::memory_order_relaxed);
    auto &p = _slots[w];
    // (a slot's storage may still be the decoder's picture before, for its strips' lower lines: Frame::rest)
    if (next(w) == _read.load(std::memory_order_acquire) || p.rgbx.use_count() != 1) {
      ++dropped;
      return;
    }
    p.rgbx.swap(picture);
    p.layer = f.layer;
    p.shown_id = shown_id;
    p.kept_at = std::chrono::steady_clock::now();
    p.captured_ns = f.times.t_last > 0 ? int64_t(f.times.t_last * 1e9) :
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    _write.store(next(w), std::memory_order_release);
    wake();
  }

  // Single reader. Publishing the write index makes every line visible together. A slot stays the reader's until
  // release(), including while the GPU driver is copying its pixels.
  const Picture *front() const {
    const unsigned r = _read.load(std::memory_order_relaxed);
    return r == _write.load(std::memory_order_acquire) ? nullptr : &_slots[r];
  }
  // How many pictures wait, the one in front among them.
  unsigned waiting() const {
    return (_write.load(std::memory_order_acquire) + kSlots - _read.load(std::memory_order_relaxed)) % kSlots;
  }
  void release() { _read.store(next(_read.load(std::memory_order_relaxed)), std::memory_order_release); }
  std::atomic<unsigned> dropped{0};
  std::atomic<bool> changed{false};  // a picture of another size came: the clip ends once the queue is empty

private:
  static constexpr unsigned kSlots = 5;  // one index kept empty to tell full from empty
  static unsigned next(unsigned i) { return (i + 1) % kSlots; }
  const int _width, _height;
  std::array<Picture, kSlots> _slots;
  std::atomic<unsigned> _read{0}, _write{0};
  Wake _wake;
};
}  // namespace kp
