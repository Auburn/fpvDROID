#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

namespace kp {

// Bounded mono PCM FIFO. Stale-backlog recovery is opt-in: live monitoring prefers fresh audio,
// while DVR must preserve every sample (and represent overflow as a recording gap).
class PcmQueue {
public:
  static constexpr size_t kCapacity = 48000;
  static constexpr size_t kStaleWatermark = 2880;  // 60 ms at 48 kHz
  static constexpr size_t kRecoveryDepth = 1440;   // 30 ms at 48 kHz

  explicit PcmQueue(bool recover_stale = false) : recover_stale_(recover_stale), data_(kCapacity, 0.f) {}

  void push(const float *p, size_t n) {
    std::lock_guard<std::mutex> lock(m_);
    for (size_t i = 0; i < n; ++i) {
      if (size_ == kCapacity) {
        head_ = (head_ + 1) % kCapacity;
        --size_;
        ++dropped_;
      }
      data_[(head_ + size_) % kCapacity] = std::clamp(p[i], -1.f, 1.f);
      ++size_;
    }
  }

  int read(float *p, size_t n) {
    std::lock_guard<std::mutex> lock(m_);
    if (recover_stale_ && size_ > kStaleWatermark) {
      const size_t stale = size_ - kRecoveryDepth;
      head_ = (head_ + stale) % kCapacity;
      size_ -= stale;
      dropped_ += stale;
    }
    const size_t take = std::min(n, size_);
    for (size_t i = 0; i < take; ++i) p[i] = data_[(head_ + i) % kCapacity];
    head_ = (head_ + take) % kCapacity;
    size_ -= take;
    return static_cast<int>(take);
  }

  int queued() const {
    std::lock_guard<std::mutex> lock(m_);
    return static_cast<int>(size_);
  }

  uint64_t take_dropped() {
    std::lock_guard<std::mutex> lock(m_);
    const uint64_t count = dropped_;
    dropped_ = 0;
    return count;
  }

  // Retune/disable clears queued samples, but must not erase unreported overflow/recovery telemetry.
  void clear(bool preserve_dropped = true) {
    std::lock_guard<std::mutex> lock(m_);
    head_ = size_ = 0;
    if (!preserve_dropped) dropped_ = 0;
  }

private:
  const bool recover_stale_;
  mutable std::mutex m_;
  std::vector<float> data_;
  size_t head_ = 0, size_ = 0;
  uint64_t dropped_ = 0;
};

}  // namespace kp
