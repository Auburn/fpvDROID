#include "optical_measurement.h"

#include <cmath>
#include <iostream>

namespace {
bool check(bool ok, const char *what) {
  if (!ok) std::cerr << "FAIL: " << what << '\n';
  return ok;
}
constexpr uint8_t kGood = 2 | 4 | 16 | 32 | 64;
kp::OpticalMeasurement::Config cfg() {
  kp::OpticalMeasurement::Config c;
  c.roi.row_begin = 100; c.roi.row_end = 132; c.roi.bin_begin = 8; c.roi.bin_end = 24;
  return c;
}
kp::OpticalLineSample line(uint64_t field, int row, uint8_t luma, double t, uint64_t stream = 1,
                           uint64_t decoder = 1) {
  kp::OpticalLineSample s;
  s.input_stream_generation = stream; s.decoder_instance_generation = decoder;
  s.field_sequence = field; s.picture_row = row; s.field_parity = static_cast<int8_t>(field & 1u); s.flags = kGood;
  s.source_line_time_s = t; s.row_completion_time_s = t + 30e-6;
  s.luma.fill(luma);
  return s;
}
double transition_time(int i) {
  double t = 10.0;
  for (int j = 0; j <= i; ++j) t += 0.145 + static_cast<double>((j * 37 + 5) % 83) / 1000.0;
  return t;
}
bool white_at(double t, double delay) {
  bool v = false;
  for (int i = 0; i < 56; ++i) if (transition_time(i) + delay <= t) v = ((i & 1) == 0);
  return v;
}
void feed(kp::OpticalMeasurement &m, double delay, double from, double to, uint64_t &field,
          uint64_t stream = 1, uint64_t decoder = 1) {
  for (double t0 = from; t0 < to; t0 += 0.02, ++field)
    for (int r = 100; r < 132; ++r) {
      const double t = t0 + (r - 100) * 64e-6;
      m.push_line(line(field, r, white_at(t, delay) ? 235 : 16, t, stream, decoder));
    }
}
bool full_run_recovers_delay_and_flushes_final_field() {
  kp::OpticalMeasurement m(cfg());
  if (!check(m.valid(), "valid config")) return false;
  for (int i = 0; i < 56; ++i) if (!m.record_presented(transition_time(i), (i & 1) == 0)) return false;
  uint64_t field = 0;
  feed(m, 0.150, transition_time(0) + 0.5, transition_time(55) + 0.1, field);
  const auto first_before = m.stats().first_observations;
  const auto full_before = m.stats().full_observations;
  if (!check(m.finish_run(), "run accepted")) return false;
  if (!check(m.stats().first_observations == first_before + 1 &&
             m.stats().full_observations == full_before + 1,
             "finish_run flushes and consumes the final complete field")) return false;
  const auto s = m.summary();
  if (!check(s.completed_runs == 1 && std::abs(s.first_pixel.samples.median_ms - 150.0) <= 4.0 &&
                 std::abs(s.full_frame.samples.median_ms - 150.0) <= 5.0,
             "median recovers the injected 150 ms delay (synthetic only)")) return false;
  if (!check(s.first_pixel.latest.valid && s.full_frame.latest.valid &&
                 s.first_pixel.latest.agreement >= 0.82 && s.full_frame.latest.agreement >= 0.82 &&
                 s.first_pixel.latest.peak_margin > 0.0 && s.full_frame.latest.peak_margin > 0.0,
             "last completed run retains correlation quality after next-run reset")) return false;
  if (!check(!m.finish_run(), "the next run starts clean and, with no data, yields nothing")) return false;
  const auto after_empty = m.summary();
  return check(!after_empty.first_pixel.latest.valid && !after_empty.full_frame.latest.valid,
               "an empty subsequent attempt replaces the prior attempt's quality diagnostics");
}
bool no_presented_timestamps_means_no_result() {
  kp::OpticalMeasurement m(cfg());
  uint64_t field = 0;
  feed(m, 0.150, 10.0, 22.0, field);
  return check(!m.finish_run() && !m.summary().first_pixel.samples.valid &&
                   !m.summary().full_frame.samples.valid,
               "video alone never produces a latency value");
}
bool source_restart_discards_the_run() {
  kp::OpticalMeasurement m(cfg());
  for (int i = 0; i < 56; ++i) m.record_presented(transition_time(i), (i & 1) == 0);
  uint64_t field = 0;
  feed(m, 0.150, transition_time(0) + 0.5, transition_time(28), field, 1, 1);
  feed(m, 0.150, transition_time(28), transition_time(55) + 0.1, field, 2, 3);
  if (!check(m.stats().invalidated_runs >= 1, "a generation change invalidates the run")) return false;
  return check(!m.finish_run() && m.summary().completed_runs == 0,
               "no latency is reported across a source restart");
}
bool abort_and_clear_keep_state_consistent() {
  kp::OpticalMeasurement m(cfg());
  for (int i = 0; i < 56; ++i) m.record_presented(transition_time(i), (i & 1) == 0);
  uint64_t field = 0;
  feed(m, 0.150, transition_time(0) + 0.5, transition_time(55) + 0.1, field);
  m.abort_run();
  if (!check(!m.finish_run(), "an aborted run leaves nothing to evaluate")) return false;
  m.clear();
  const auto s = m.summary();
  return check(m.stats().lines_in == 0 && s.completed_runs == 0 &&
                   !s.first_pixel.latest.valid && !s.full_frame.latest.valid,
               "clear resets statistics, samples and retained diagnostics");
}
bool invalid_config_is_inert() {
  auto c = cfg(); c.roi.bin_end = 99;
  kp::OpticalMeasurement m(c);
  m.push_line(line(1, 100, 200, 1.0));
  return check(!m.valid() && m.stats().lines_in == 0, "invalid ROI config ignores input");
}
}  // namespace
int main() {
  bool ok = full_run_recovers_delay_and_flushes_final_field();
  ok = no_presented_timestamps_means_no_result() && ok;
  ok = source_restart_discards_the_run() && ok;
  ok = abort_and_clear_keep_state_consistent() && ok;
  ok = invalid_config_is_inert() && ok;
  if (!ok) return 1;
  std::cout << "optical measurement tests passed\n";
  return 0;
}
