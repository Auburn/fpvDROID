// Bounded decoder-line telemetry for the optical loopback diagnostic.
#pragma once
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

#include "video.h"

namespace kp {

struct OpticalLineSample {
  static constexpr size_t kLumaBins = 32;
  uint64_t input_stream_generation = 0;
  uint64_t decoder_instance_generation = 0;
  uint64_t field_sequence = 0;
  uint64_t decoder_line_index = 0;
  int32_t picture_row = -1;
  int8_t field_parity = -1;
  uint8_t flags = 0;  // PAL, identity, sync lock, holdover, samples, source-time, completion-time
  double source_line_time_s = 0;
  double row_completion_time_s = 0;
  std::array<uint8_t, kLumaBins> luma{};
};

// Single-producer (decoder thread), single serialized JNI-side consumer, fixed-capacity queue.
// The decoder callback copies 32 luma summaries and metadata: no allocation, JNI call or waiting.
class OpticalLineCapture {
 public:
  static constexpr size_t kCapacity = 4096;
  bool push(const CompletedLine &line);
  bool pop(OpticalLineSample &sample);
  uint64_t dropped() const { return _dropped.load(std::memory_order_relaxed); }
  void set_enabled(bool enabled) { _enabled.store(enabled, std::memory_order_release); }
  bool enabled() const { return _enabled.load(std::memory_order_acquire); }
  void clear();

 private:
  std::array<OpticalLineSample, kCapacity> _queue{};
  alignas(64) std::atomic<uint64_t> _write{0};
  alignas(64) std::atomic<uint64_t> _read{0};
  std::atomic<uint64_t> _dropped{0};
  std::atomic<bool> _enabled{false};
};

}  // namespace kp
