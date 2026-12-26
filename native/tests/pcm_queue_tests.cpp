// kp_pcm_queue_tests: stale recovery is live-only; DVR retains continuity and queue telemetry survives clears.
#include <cstdint>
#include <cstdio>
#include <vector>

#include "../jni/pcm_queue.h"

using kp::PcmQueue;

static int g_checks = 0, g_failed = 0;
#define CHECK(c) do { \
  ++g_checks; \
  if (!(c)) { ++g_failed; std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); } \
} while (0)

static std::vector<float> sequence(size_t n, float first = 0.f) {
  std::vector<float> values(n);
  // PCM samples are clamped to [-1, 1]; keep the test sequence in that range
  // while retaining distinct values for FIFO order and stale-recovery checks.
  for (size_t i = 0; i < n; ++i) values[i] = first + static_cast<float>(i) * 0.00001f;
  return values;
}

static void live_queue_recovers_stale_backlog_to_thirty_ms() {
  PcmQueue q(true);
  const auto input = sequence(PcmQueue::kStaleWatermark + 1);
  q.push(input.data(), input.size());
  std::vector<float> output(PcmQueue::kRecoveryDepth);
  CHECK(q.read(output.data(), output.size()) == static_cast<int>(output.size()));
  CHECK(output.front() == input[input.size() - PcmQueue::kRecoveryDepth]);
  CHECK(q.queued() == 0);
  CHECK(q.take_dropped() == PcmQueue::kStaleWatermark + 1 - PcmQueue::kRecoveryDepth);
}

static void live_queue_recovers_large_stall_backlog_in_one_read() {
  PcmQueue q(true);
  const size_t backlog = 24000;  // 500 ms: the fast path must not wait for PI drift correction.
  const auto input = sequence(backlog);
  q.push(input.data(), input.size());
  std::vector<float> output(PcmQueue::kRecoveryDepth);
  CHECK(q.read(output.data(), output.size()) == static_cast<int>(output.size()));
  CHECK(output.front() == input[backlog - PcmQueue::kRecoveryDepth]);
  CHECK(q.queued() == 0);
  CHECK(q.take_dropped() == backlog - PcmQueue::kRecoveryDepth);
}

static void live_queue_does_not_recover_at_the_watermark() {
  PcmQueue q(true);
  const auto input = sequence(PcmQueue::kStaleWatermark);
  q.push(input.data(), input.size());
  std::vector<float> output(input.size());
  CHECK(q.read(output.data(), output.size()) == static_cast<int>(input.size()));
  CHECK(output.front() == input.front() && output.back() == input.back());
  CHECK(q.take_dropped() == 0);
}

static void dvr_queue_preserves_backlog_above_live_watermark() {
  PcmQueue q(false);
  const auto input = sequence(PcmQueue::kStaleWatermark + 1);
  q.push(input.data(), input.size());
  std::vector<float> output(input.size());
  CHECK(q.read(output.data(), output.size()) == static_cast<int>(input.size()));
  CHECK(output == input);
  CHECK(q.take_dropped() == 0);
}

static void queue_wraparound_preserves_order() {
  PcmQueue q(false);
  const auto first = sequence(PcmQueue::kCapacity - 10);
  q.push(first.data(), first.size());
  std::vector<float> consumed(first.size());
  CHECK(q.read(consumed.data(), consumed.size()) == static_cast<int>(consumed.size()));
  const auto second = sequence(30, -0.8f);
  q.push(second.data(), second.size());
  std::vector<float> output(second.size());
  CHECK(q.read(output.data(), output.size()) == static_cast<int>(output.size()));
  CHECK(output == second);
}

static void clear_does_not_erase_unreported_drop_telemetry() {
  PcmQueue q(false);
  const auto input = sequence(PcmQueue::kCapacity + 7);
  q.push(input.data(), input.size());
  CHECK(q.take_dropped() == 7);
  q.clear();
  const auto more = sequence(PcmQueue::kCapacity + 3);
  q.push(more.data(), more.size());
  q.clear();
  CHECK(q.queued() == 0);
  CHECK(q.take_dropped() == 3);
}

static void recording_boundary_can_reset_dvr_drop_telemetry() {
  PcmQueue q(false);
  const auto input = sequence(PcmQueue::kCapacity + 5);
  q.push(input.data(), input.size());
  q.clear(false);
  CHECK(q.queued() == 0);
  CHECK(q.take_dropped() == 0);
}

int main() {
  live_queue_recovers_stale_backlog_to_thirty_ms();
  live_queue_recovers_large_stall_backlog_in_one_read();
  live_queue_does_not_recover_at_the_watermark();
  dvr_queue_preserves_backlog_above_live_watermark();
  queue_wraparound_preserves_order();
  clear_does_not_erase_unreported_drop_telemetry();
  recording_boundary_can_reset_dvr_drop_telemetry();
  std::fprintf(stderr, "pcm_queue: %d checks, %d failures\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
