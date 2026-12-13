#include "optical_line_capture.h"

#include <array>
#include <cstdint>
#include <iostream>

namespace {
bool check(bool ok, const char *what) {
  if (!ok) std::cerr << "FAIL: " << what << '\n';
  return ok;
}
kp::CompletedLine line(std::array<uint32_t, 64> &pixels) {
  kp::CompletedLine out;
  out.pixels = pixels.data();
  out.width = static_cast<int>(pixels.size());
  out.pal = true;
  out.field_parity = 1;
  out.field_sequence = 42;
  out.picture_row = 123;
  out.decoder_line_index = 464;
  out.input_stream_generation = 7;
  out.decoder_instance_generation = 9;
  out.identity_valid = true;
  out.source_line_time_estimate = 1.25;
  out.source_line_time_valid = true;
  out.row_completion_time_estimate = 1.27;
  out.row_completion_time_valid = true;
  out.samples_valid = true;
  out.hsync_locked = true;
  return out;
}
bool captures_luma_and_metadata() {
  kp::OpticalLineCapture capture;
  capture.set_enabled(true);
  std::array<uint32_t, 64> pixels{};
  pixels.fill(0xff000000u);
  for (int x = 16; x < 48; ++x) pixels[static_cast<size_t>(x)] = 0xfffefefeu;
  auto source = line(pixels);
  if (!check(capture.push(source), "valid decoded line is captured when enabled")) return false;
  kp::OpticalLineSample sample;
  if (!check(capture.pop(sample), "captured line can be drained")) return false;
  if (!check(sample.input_stream_generation == 7 && sample.decoder_instance_generation == 9 &&
             sample.field_sequence == 42 && sample.picture_row == 123 && sample.field_parity == 1,
             "decoder identity and raster coordinates are preserved")) return false;
  if (!check((sample.flags & 0x66u) == 0x66u, "identity, sync and timestamp validity flags are preserved")) return false;
  if (!check(sample.source_line_time_s == 1.25 && sample.row_completion_time_s == 1.27,
             "source and completion timestamps remain distinct")) return false;
  return check(sample.luma[0] < 8 && sample.luma[8] > 245 && sample.luma[31] < 8,
               "thirty-two horizontal luma bins preserve a narrow bright central patch");
}
bool bounded_overflow_and_invalid_rows() {
  kp::OpticalLineCapture capture;
  capture.set_enabled(true);
  std::array<uint32_t, 64> pixels{};
  auto source = line(pixels);
  for (size_t i = 0; i < kp::OpticalLineCapture::kCapacity; ++i)
    if (!capture.push(source)) return false;
  if (!check(!capture.push(source), "full queue drops rather than blocking or overwriting")) return false;
  if (!check(capture.dropped() == 1, "queue overflow is counted")) return false;
  kp::CompletedLine invalid = source;
  invalid.width = 0;
  if (!check(!capture.push(invalid) && capture.dropped() == 2,
             "invalid line is rejected and counted")) return false;
  kp::OpticalLineSample sample;
  size_t drained = 0;
  while (capture.pop(sample)) ++drained;
  return check(drained == kp::OpticalLineCapture::kCapacity,
               "all accepted records drain exactly once");
}
bool every_completed_line_is_preserved() {
  kp::OpticalLineCapture capture;
  capture.set_enabled(true);
  std::array<uint32_t, 64> pixels{};
  auto source = line(pixels);
  size_t accepted = 0;
  for (uint64_t index = 0; index < 32; ++index) {
    source.decoder_line_index = index;
    if (capture.push(source)) ++accepted;
  }
  if (!check(accepted == 32, "every completed decoder line is captured")) return false;
  if (!check(capture.dropped() == 0, "intentional decimation is removed and no rows are lost")) return false;
  kp::OpticalLineSample sample;
  size_t drained = 0;
  while (capture.pop(sample)) ++drained;
  return check(drained == 32, "all raster rows remain drainable in source order");
}
bool sustained_rate_drain_has_headroom(uint64_t line_rate) {
  kp::OpticalLineCapture capture;
  capture.set_enabled(true);
  std::array<uint32_t, 64> pixels{};
  auto source = line(pixels);
  constexpr uint64_t kDurationUs = 30'000'000;
  constexpr uint64_t kPollUs = 66'000;
  constexpr size_t kDrainBatch = 2048;
  uint64_t next_poll_us = kPollUs;
  uint64_t poll_number = 1;
  size_t max_backlog = 0;
  size_t max_residual = 0;
  bool previous_poll_left_backlog = false;
  size_t drained = 0;

  // Deterministic producer/consumer cadence model: real PAL/NTSC row arrival times,
  // 66 ms effective polling (33 ms delay plus 33 ms processing budget), and repeatable 150 ms / 100 ms service intervals to model scheduler stalls.
  for (uint64_t index = 0;; ++index) {
    const uint64_t arrival_us = (index * 1'000'000) / line_rate;
    if (arrival_us >= kDurationUs) break;
    source.decoder_line_index = index;
    if (!capture.push(source)) return check(false, "sustained PAL/NTSC producer never overflows");

    if (arrival_us >= next_poll_us) {
      const size_t backlog = static_cast<size_t>(index + 1) - drained;
      if (backlog > max_backlog) max_backlog = backlog;
      kp::OpticalLineSample sample;
      size_t batch = 0;
      while (batch < kDrainBatch && capture.pop(sample)) { ++batch; ++drained; }
      const size_t residual = backlog - batch;
      if (residual > max_residual) max_residual = residual;
      if (previous_poll_left_backlog && residual != 0)
        return check(false, "a delayed poll's residual backlog clears by the next poll");
      previous_poll_left_backlog = residual != 0;

      ++poll_number;
      const uint64_t interval_us = (poll_number % 61 == 0) ? 150'000 :
                                   (poll_number % 173 == 0) ? 100'000 : kPollUs;
      next_poll_us += interval_us;
    }
  }

  kp::OpticalLineSample sample;
  while (capture.pop(sample)) ++drained;
  const size_t produced = static_cast<size_t>((kDurationUs * line_rate) / 1'000'000);
  if (!check(drained == produced, "all sustained PAL/NTSC-rate rows drain exactly once")) return false;
  if (!check(capture.dropped() == 0, "sustained PAL/NTSC polling has no queue drops")) return false;
  if (!check(max_residual < kp::OpticalLineCapture::kCapacity,
             "residual backlog after a delayed poll remains bounded")) return false;
  return check(max_backlog < kp::OpticalLineCapture::kCapacity,
               "queue remains bounded through periodic 150 ms and 100 ms poll stalls");
}
bool sustained_pal_ntsc_rate_drain_has_headroom() {
  constexpr uint64_t kPalLinesPerSecond = 15'625;
  constexpr uint64_t kNtscLinesPerSecond = 15'734;
  return sustained_rate_drain_has_headroom(kPalLinesPerSecond) &&
         sustained_rate_drain_has_headroom(kNtscLinesPerSecond);
}
bool disabled_capture_is_inert() {
  kp::OpticalLineCapture capture;
  std::array<uint32_t, 64> pixels{};
  auto source = line(pixels);
  if (!check(!capture.push(source), "capture is disabled by default")) return false;
  if (!check(capture.dropped() == 0, "disabled capture does not count ordinary decoder lines as drops")) return false;
  capture.set_enabled(true);
  if (!check(capture.push(source), "capture can be enabled")) return false;
  capture.set_enabled(false);
  if (!check(!capture.push(source), "capture stops accepting rows when disabled")) return false;
  return check(capture.dropped() == 0, "disabled rows are not counted as queue overflow");
}
}
int main() {
  if (!captures_luma_and_metadata() || !bounded_overflow_and_invalid_rows() ||
      !every_completed_line_is_preserved() || !sustained_pal_ntsc_rate_drain_has_headroom() ||
      !disabled_capture_is_inert()) return 1;
  std::cout << "Optical line capture tests passed\n";
  return 0;
}
