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
// Feeds a synthetic PAL-field raster; stops at `stop_t` (exclusive) so tests can interrupt a run.
void feed(kp::OpticalMeasurement &m, double delay, double from, double to, uint64_t &field,
          uint64_t stream = 1, uint64_t decoder = 1) {
  for (double t0 = from; t0 < to; t0 += 0.02, ++field)
    for (int r = 100; r < 132; ++r) {
      const double t = t0 + (r - 100) * 64e-6;
      m.push_line(line(field, r, white_at(t, delay) ? 235 : 16, t, stream, decoder));
    }
}
bool full_run_recovers_delay_and_next_run_starts_clean() {
  kp::OpticalMeasurement m(cfg());
  if (!check(m.valid(), "valid config")) return false;
  for (int i = 0; i < 56; ++i) if (!m.record_presented(transition_time(i), (i & 1) == 0)) return false;
  uint64_t field = 0;
  feed(m, 0.150, transition_time(0) + 0.5, transition_time(55) + 0.1, field);
  const auto st = m.stats();
  if (!check(st.first_observations >= 32 && st.full_observations >= 32 && st.invalidated_runs == 0,
             "observations reach the session without invalidation")) return false;
  if (!check(m.finish_run(), "run accepted")) return false;
  const auto s = m.summary();
  if (!check(s.completed_runs == 1 && std::abs(s.first_pixel.samples.median_ms - 150.0) <= 4.0 &&
                 std::abs(s.full_frame.samples.median_ms - 163.0) <= 5.0,
             "first-row timing recovers 150 ms and two-field completion adds one 20 ms field period (synthetic only)")) return false;
  if (!check(s.first_pixel.latest.valid && s.full_frame.latest.valid,
             "last-run correlation quality survives the automatic next-run reset")) return false;
  return check(!m.finish_run(), "the next run starts clean and, with no data, yields nothing");
}
bool finish_run_flushes_the_final_buffered_field() {
  kp::OpticalMeasurement m(cfg());
  if (!m.record_presented(0.5, false) || !m.record_presented(0.8, true) ||
      !m.record_presented(1.01, false)) return false;
  for (int r = 100; r < 132; ++r)
    m.push_line(line(1, r, 230, 1.0 + (r - 100) * 64e-6));
  // The first row of field 2 finalizes field 1, but field 2 remains buffered.
  // Keep the entire second field white so it is a complete, matching opposite-parity field.
  m.push_line(line(2, 100, 230, 1.02));
  for (int r = 101; r < 132; ++r)
    m.push_line(line(2, r, 230, 1.02 + (r - 100) * 64e-6));
  if (!check(m.stats().full_observations == 0,
             "one complete field is not a reconstructed frame")) return false;
  m.finish_run();
  return check(m.stats().full_observations == 1,
               "finish_run pairs the final field with its adjacent opposite-parity field");
}

bool full_frame_requires_adjacent_opposite_parity_fields() {
  kp::OpticalMeasurement m(cfg());
  if (!m.record_presented(0.5, false) || !m.record_presented(0.8, true) ||
      !m.record_presented(1.0, false)) return false;
  // First two fields deliberately claim the same parity. They must not be paired.
  for (int field = 1; field <= 3; ++field) {
    const int parity = field == 3 ? 1 : 0;
    for (int row = 100; row < 132; ++row) {
      auto sample = line(static_cast<uint64_t>(field), row, 16,
                         2.0 + field * 0.02 + (row - 100) * 64e-6);
      sample.field_parity = static_cast<int8_t>(parity);
      m.push_line(sample);
    }
  }
  if (!check(m.stats().full_observations == 0,
             "a same-parity pair is rejected before the final field is flushed")) return false;
  m.finish_run();
  return check(m.stats().full_observations == 1,
               "the next adjacent opposite-parity pair produces one reconstructed frame observation");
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
  feed(m, 0.150, transition_time(28), transition_time(55) + 0.1, field, 2, 3);  // decoder restarted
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
  return check(m.stats().lines_in == 0 && m.summary().completed_runs == 0, "clear resets stats and samples");
}

bool mixed_presentation_sources_invalidate_only_the_current_run() {
  kp::OpticalMeasurement m(cfg());
  for (int i = 0; i < 56; ++i) m.record_presented(transition_time(i), (i & 1) == 0);
  uint64_t field = 0;
  feed(m, 0.150, transition_time(0) + 0.5, transition_time(55) + 0.1, field);
  if (!check(m.finish_run(), "first consistent run produces a result")) return false;
  if (!check(m.summary().first_pixel.latest.valid, "first run's result is available")) return false;

  if (!m.record_presented(30.0, false, false)) return false;
  if (!check(!m.record_presented(30.3, true, true),
             "a run cannot mix HWUI commit proxy and SurfaceFlinger present-fence time")) return false;
  if (!check(!m.finish_run() && m.stats().transitions_rejected == 1,
             "mixed-source run is rejected")) return false;
  const auto summary = m.summary();
  if (!check(!summary.first_pixel.latest.valid && !summary.full_frame.latest.valid,
             "a rejected run cannot display the previous run's latency as its latest result")) return false;
  if (!check(summary.first_pixel.samples.valid,
             "previous accepted samples remain available for the session median")) return false;
  return check(m.record_presented(31.0, false, true),
               "the next run can select one consistent timestamp source");
}

bool invalid_config_is_inert() {
  auto c = cfg(); c.roi.bin_end = 99;
  kp::OpticalMeasurement m(c);
  m.push_line(line(1, 100, 200, 1.0));
  return check(!m.valid() && m.stats().lines_in == 0, "invalid ROI config ignores input");
}
}  // namespace
int main() {
  bool ok = full_run_recovers_delay_and_next_run_starts_clean();
  ok = finish_run_flushes_the_final_buffered_field() && ok;
  ok = full_frame_requires_adjacent_opposite_parity_fields() && ok;
  ok = no_presented_timestamps_means_no_result() && ok;
  ok = source_restart_discards_the_run() && ok;
  ok = abort_and_clear_keep_state_consistent() && ok;
  ok = mixed_presentation_sources_invalidate_only_the_current_run() && ok;
  ok = invalid_config_is_inert() && ok;
  if (!ok) return 1;
  std::cout << "optical measurement tests passed\n";
  return 0;
}
