#include "optical_line_capture.h"

namespace kp {

bool OpticalLineCapture::push(const CompletedLine &line) {
  if (!_enabled.load(std::memory_order_relaxed)) return false;
  // Keep every completed line: row identity and line timestamps are needed to distinguish first-pixel
  // arrival from complete-ROI coverage. The queue is bounded and overflow is explicit.
  if (!line.pixels || line.width < static_cast<int>(OpticalLineSample::kLumaBins) ||
      line.width > 4096) {
    _dropped.fetch_add(1, std::memory_order_relaxed);
    return false;
  }
  const uint64_t write = _write.load(std::memory_order_relaxed);
  const uint64_t read = _read.load(std::memory_order_acquire);
  if (write - read >= kCapacity) {
    _dropped.fetch_add(1, std::memory_order_relaxed);
    return false;
  }

  OpticalLineSample sample;
  sample.input_stream_generation = line.input_stream_generation;
  sample.decoder_instance_generation = line.decoder_instance_generation;
  sample.field_sequence = line.field_sequence;
  sample.decoder_line_index = line.decoder_line_index;
  sample.picture_row = static_cast<int32_t>(line.picture_row);
  sample.field_parity = static_cast<int8_t>(line.field_parity);
  sample.flags = static_cast<uint8_t>((line.pal ? 1u : 0u) |
      (line.identity_valid ? 2u : 0u) | (line.hsync_locked ? 4u : 0u) |
      (line.holdover ? 8u : 0u) | (line.samples_valid ? 16u : 0u) |
      (line.source_line_time_valid ? 32u : 0u) |
      (line.row_completion_time_valid ? 64u : 0u));
  sample.source_line_time_s = line.source_line_time_valid ? line.source_line_time_estimate : 0.0;
  sample.row_completion_time_s = line.row_completion_time_valid ? line.row_completion_time_estimate : 0.0;

  // Frame pixels are byte-ordered RGBX. Thirty-two horizontal luma bins preserve enough spatial
  // detail for coarse ROI classification while keeping the diagnostic record compact.
  for (size_t bin = 0; bin < OpticalLineSample::kLumaBins; ++bin) {
    const int begin = static_cast<int>((static_cast<int64_t>(line.width) * bin) /
                                       OpticalLineSample::kLumaBins);
    const int end = static_cast<int>((static_cast<int64_t>(line.width) * (bin + 1)) /
                                     OpticalLineSample::kLumaBins);
    uint64_t sum = 0;
    for (int x = begin; x < end; ++x) {
      const uint32_t p = line.pixels[x];
      const uint32_t red = p & 0xffu;
      const uint32_t green = (p >> 8) & 0xffu;
      const uint32_t blue = (p >> 16) & 0xffu;
      sum += (77u * red + 150u * green + 29u * blue) >> 8;
    }
    sample.luma[bin] = static_cast<uint8_t>(sum / static_cast<uint64_t>(end - begin));
  }

  _queue[write % kCapacity] = sample;
  _write.store(write + 1, std::memory_order_release);
  return true;
}

bool OpticalLineCapture::pop(OpticalLineSample &sample) {
  const uint64_t read = _read.load(std::memory_order_relaxed);
  const uint64_t write = _write.load(std::memory_order_acquire);
  if (read == write) return false;
  sample = _queue[read % kCapacity];
  _read.store(read + 1, std::memory_order_release);
  return true;
}

void OpticalLineCapture::clear() {
  // Call only while the producer is stopped (radio closed) and no consumer is polling.
  _read.store(0, std::memory_order_relaxed);
  _write.store(0, std::memory_order_relaxed);
  _dropped.store(0, std::memory_order_relaxed);
  _enabled.store(false, std::memory_order_relaxed);
}

}  // namespace kp
