#include "optical_roi_observer.h"
#include "optical_session.h"

#include <cmath>
#include <iostream>
#include <limits>

namespace {
bool check(bool ok, const char *what) {
  if (!ok) std::cerr << "FAIL: " << what << '\n';
  return ok;
}
constexpr uint8_t kGood = 2 | 4 | 16 | 32 | 64;
kp::OpticalRoiObserver::Config cfg() {
  kp::OpticalRoiObserver::Config c;
  c.row_begin = 100; c.row_end = 132; c.bin_begin = 8; c.bin_end = 24;
  return c;
}
kp::OpticalLineSample line(uint64_t field, int row, uint8_t luma, double t, uint64_t stream = 1,
                           uint64_t decoder = 1, uint8_t flags = kGood, int8_t parity = -2) {
  kp::OpticalLineSample s;
  s.input_stream_generation = stream; s.decoder_instance_generation = decoder;
  s.field_sequence = field; s.picture_row = row; s.field_parity = parity == -2 ? static_cast<int8_t>(field & 1u) : parity;
  s.flags = flags;
  s.source_line_time_s = t; s.row_completion_time_s = t + 30e-6;
  s.luma.fill(luma);
  return s;
}
bool feed_field(kp::OpticalRoiObserver &o, uint64_t field, double t0, uint8_t first, uint8_t second,
                int change_row, kp::OpticalRoiObservation &out, uint64_t stream = 1, uint64_t decoder = 1) {
  bool any = false;
  for (int r = 100; r < 132; ++r)
    if (o.push(line(field, r, r >= change_row ? second : first, t0 + (r - 100) * 64e-6, stream, decoder), out))
      any = true;
  return any;
}
bool stable_fields_give_first_and_full() {
  kp::OpticalRoiObserver o(cfg());
  kp::OpticalRoiObservation out;
  if (!check(o.valid_config(), "config valid")) return false;
  feed_field(o, 1, 1.00, 230, 230, 132, out);
  if (!check(feed_field(o, 2, 1.02, 230, 230, 132, out), "next field completes the previous one")) return false;
  return check(out.full_valid && out.full_white && out.first_valid && out.first_white &&
                   std::abs(out.full_time_s - (1.00 + 31 * 64e-6 + 30e-6)) < 1e-9 &&
                   std::abs(out.first_time_s - 1.00) < 1e-9,
               "consistent field: full time is latest row completion, first time earliest row");
}
bool flush_emits_final_buffered_field_once() {
  kp::OpticalRoiObserver o(cfg());
  kp::OpticalRoiObservation out;
  for (int r = 100; r < 132; ++r)
    o.push(line(7, r, 230, 2.0 + (r - 100) * 64e-6), out);
  if (!check(o.flush(out), "flush final field without requiring a following field")) return false;
  if (!check(out.full_valid && out.full_white && out.first_valid && out.first_white,
             "flush returns the final complete field's observations")) return false;
  return check(!o.flush(out) && !out.full_valid && !out.first_valid,
               "flush is idempotent and cannot replay a field");
}
bool flush_emits_final_midfield_transition() {
  kp::OpticalRoiObserver o(cfg());
  kp::OpticalRoiObservation out;
  // Establish the baseline within this capture epoch. flush() deliberately
  // ends an epoch and clears that baseline, so it must only be used on the
  // final mixed field below.
  feed_field(o, 20, 3.00, 230, 230, 132, out);
  if (!check(feed_field(o, 21, 3.02, 230, 16, 116, out), "next field completes baseline")) return false;
  if (!check(o.flush(out), "flush final field containing an in-field transition")) return false;
  const double expected_first_time = 3.02 + 16 * 64e-6;
  if (!(out.first_valid && !out.first_white && !out.full_valid &&
        std::abs(out.first_time_s - expected_first_time) < 1e-9)) {
    std::cerr << "flush transition detail: first_valid=" << out.first_valid
              << " first_white=" << out.first_white << " full_valid=" << out.full_valid
              << " first_time_s=" << out.first_time_s
              << " expected_first_time_s=" << expected_first_time
              << " rejected_lines=" << o.rejected_lines() << '\\n';
  }
  return check(out.first_valid && !out.first_white && !out.full_valid &&
                   std::abs(out.first_time_s - expected_first_time) < 1e-9,
               "final mixed field retains line-quantized first-change evidence only");
}
bool flush_does_not_carry_image_state_into_next_capture() {
  kp::OpticalRoiObserver o(cfg());
  kp::OpticalRoiObservation out;
  for (int r = 100; r < 132; ++r)
    o.push(line(1, r, 230, 4.0 + (r - 100) * 64e-6), out);
  if (!o.flush(out) || !out.full_valid || !out.full_white) return false;
  // A new capture begins after flush. Its first field changes partway through;
  // without a prior baseline, that mixed field cannot become transition evidence.
  for (int r = 100; r < 132; ++r)
    o.push(line(2, r, r >= 116 ? 16 : 230, 5.0 + (r - 100) * 64e-6, 2, 2), out);
  if (!check(o.flush(out), "flush first field of the next capture")) return false;
  return check(!out.first_valid && !out.full_valid,
               "image state from a completed capture is not reused as a transition baseline");
}
bool mid_field_transition_reports_first_only() {
  kp::OpticalRoiObserver o(cfg());
  kp::OpticalRoiObservation out;
  feed_field(o, 1, 1.00, 230, 230, 132, out);
  feed_field(o, 2, 1.02, 230, 20, 116, out);
  if (!check(feed_field(o, 3, 1.04, 20, 20, 132, out), "field 2 finishes")) return false;
  if (!check(out.first_valid && !out.first_white &&
                 std::abs(out.first_time_s - (1.02 + 16 * 64e-6)) < 1e-9,
             "first change is the earliest row already in the new state")) return false;
  return check(!out.full_valid, "mixed field yields no full-ROI observation");
}
bool undecided_missing_and_flagged_rows_are_omitted() {
  kp::OpticalRoiObserver o(cfg());
  kp::OpticalRoiObservation out;
  feed_field(o, 1, 1.00, 128, 128, 132, out);
  feed_field(o, 2, 1.02, 230, 230, 132, out);
  if (!check(!out.full_valid && !out.first_valid, "undecided luminance is not guessed")) return false;
  if (!check(o.rejected_lines() == 32, "undecided rows are counted")) return false;
  kp::OpticalRoiObserver p(cfg());
  for (int r = 100; r < 120; ++r) p.push(line(1, r, 230, 1.0 + r * 1e-4), out);
  p.push(line(2, 100, 230, 1.02), out);
  if (!check(!out.full_valid, "insufficient row coverage yields no observation")) return false;
  kp::OpticalRoiObserver q(cfg());
  feed_field(q, 1, 1.00, 230, 230, 132, out);
  for (int r = 100; r < 132; ++r) q.push(line(2, r, 230, 1.02 + r * 1e-4, 1, 1, kGood & ~64), out);
  q.push(line(3, 100, 230, 1.04), out);
  return check(!out.full_valid, "rows without a completion timestamp are rejected");
}
bool generation_change_drops_established_state() {
  kp::OpticalRoiObserver o(cfg());
  kp::OpticalRoiObservation out;
  feed_field(o, 1, 1.00, 230, 230, 132, out);
  feed_field(o, 2, 1.02, 230, 230, 132, out);
  feed_field(o, 3, 1.04, 230, 20, 116, out, 2, 5);
  feed_field(o, 4, 1.06, 20, 20, 132, out, 2, 5);
  return check(o.generation_resets() >= 1 && !out.first_valid && !out.full_valid,
               "state is not carried across source/decoder generations");
}
bool invalid_timestamps_are_rejected() {
  kp::OpticalRoiObserver o(cfg());
  kp::OpticalRoiObservation out;
  auto nan_source = line(1, 100, 230, 1.00);
  nan_source.source_line_time_s = std::numeric_limits<double>::quiet_NaN();
  o.push(nan_source, out);
  auto infinite_completion = line(1, 101, 230, 1.01);
  infinite_completion.row_completion_time_s = std::numeric_limits<double>::infinity();
  o.push(infinite_completion, out);
  auto reversed = line(1, 102, 230, 1.02);
  reversed.row_completion_time_s = 1.019;
  o.push(reversed, out);
  for (int r = 103; r < 132; ++r) o.push(line(1, r, 230, 1.00 + (r - 100) * 64e-6), out);
  o.push(line(2, 100, 230, 1.04), out);
  return check(o.rejected_lines() == 3 && !out.full_valid && !out.first_valid,
               "non-finite and reversed timestamps are rejected and do not count toward ROI coverage");
}
bool parity_mismatch_is_rejected() {
  auto config = cfg();
  config.min_rows = 16;  // Prove one bad-parity row poisons the field even with partial coverage configured.
  kp::OpticalRoiObserver o(config);
  kp::OpticalRoiObservation out;
  for (int r = 100; r < 132; ++r)
    o.push(line(10, r, 230, 1.0 + (r - 100) * 64e-6, 1, 1, kGood, 0), out);
  for (int r = 100; r < 132; ++r) {
    const int8_t parity = r == 115 ? 1 : 0;
    o.push(line(11, r, 20, 1.02 + (r - 100) * 64e-6, 1, 1, kGood, parity), out);
  }
  o.push(line(12, 100, 20, 1.04, 1, 1, kGood, 0), out);
  if (!check(o.rejected_lines() == 1, "one row with opposite field parity is rejected")) return false;
  if (!check(!out.full_valid && !out.first_valid, "a mixed-parity field is wholly unusable")) return false;

  kp::OpticalRoiObserver invalid(config);
  invalid.push(line(1, 100, 230, 1.0, 1, 1, kGood, -1), out);
  for (int r = 101; r < 132; ++r)
    invalid.push(line(1, r, 230, 1.0 + (r - 100) * 64e-6, 1, 1, kGood, 0), out);
  invalid.push(line(2, 100, 230, 1.04, 1, 1, kGood, 1), out);
  return check(invalid.rejected_lines() >= 1 && !out.full_valid && !out.first_valid,
               "an unknown-parity row poisons its field");
}
bool alternating_field_parity_is_supported() {
  kp::OpticalRoiObserver o(cfg());
  kp::OpticalRoiObservation out;
  for (int r = 100; r < 132; ++r)
    o.push(line(20, r, 230, 2.0 + (r - 100) * 64e-6, 7, 9, kGood, 0), out);
  for (int r = 100; r < 132; ++r)
    o.push(line(21, r, 230, 2.02 + (r - 100) * 64e-6, 7, 9, kGood, 1), out);
  o.push(line(22, 100, 230, 2.04, 7, 9, kGood, 0), out);
  return check(out.full_valid && out.full_white && out.first_valid &&
                   out.stream_generation == 7 && out.decoder_generation == 9 &&
                   out.field_sequence == 21 && out.field_parity == 1,
               "alternating parity is accepted and output provenance names the completed field");
}
bool invalid_config_rejected() {
  auto c = cfg(); c.black_max = 200; c.white_min = 100;
  auto d = cfg(); d.bin_end = 40;
  auto e = cfg(); e.row_end = 5000;
  auto f = cfg(); f.min_rows = -1;
  return check(!kp::OpticalRoiObserver(c).valid_config() && !kp::OpticalRoiObserver(d).valid_config() &&
               !kp::OpticalRoiObserver(e).valid_config() && !kp::OpticalRoiObserver(f).valid_config(),
               "invalid hysteresis/bins/rows/min_rows are rejected");
}
double transition_time(int index) {
  double t = 10.0;
  for (int j = 0; j <= index; ++j) t += 0.145 + static_cast<double>((j * 37 + 5) % 83) / 1000.0;
  return t;
}
bool white_at(double t, double delay) {
  bool v = false;
  for (int i = 0; i < 56; ++i) if (transition_time(i) + delay <= t) v = ((i & 1) == 0);
  return v;
}
bool end_to_end_synthetic_pal_fields_recover_delay() {
  kp::OpticalLatencySession session;
  session.begin_next_run(5);
  for (int i = 0; i < 56; ++i) if (!session.record_presented_transition(transition_time(i), (i & 1) == 0)) return false;
  kp::OpticalRoiObserver o(cfg());
  kp::OpticalRoiObservation out;
  const double delay = 0.140;
  size_t first = 0, full = 0;
  auto sink = [&] {
    if (out.first_valid && session.observe_first_pixel(out.first_time_s, out.first_white)) ++first;
    if (out.full_valid && session.observe_full_frame(out.full_time_s, out.full_white)) ++full;
  };
  uint64_t field = 0;
  for (double t0 = transition_time(0) + 0.5; t0 < transition_time(55) + 0.1; t0 += 0.02, ++field) {
    for (int r = 100; r < 132; ++r) {
      const double t = t0 + (r - 100) * 64e-6;
      if (o.push(line(field, r, white_at(t, delay) ? 235 : 16, t), out)) sink();
    }
  }
  if (!check(first >= 32 && full >= 32, "enough ROI observations reach the session")) return false;
  if (!check(session.finish_run(), "run accepted")) return false;
  const auto s = session.summary();
  return check(s.first_pixel.samples.valid && std::abs(s.first_pixel.samples.median_ms - 140.0) <= 4.0 &&
                   s.full_frame.samples.valid && std::abs(s.full_frame.samples.median_ms - 140.0) <= 5.0,
               "classifier + correlator recover the injected 140 ms optical delay (synthetic only)");
}
}  // namespace
int main() {
  bool ok = stable_fields_give_first_and_full();
  ok = flush_emits_final_buffered_field_once() && ok;
  ok = flush_emits_final_midfield_transition() && ok;
  ok = flush_does_not_carry_image_state_into_next_capture() && ok;
  ok = mid_field_transition_reports_first_only() && ok;
  ok = undecided_missing_and_flagged_rows_are_omitted() && ok;
  ok = generation_change_drops_established_state() && ok;
  ok = invalid_config_rejected() && ok;
  ok = parity_mismatch_is_rejected() && ok;
  ok = alternating_field_parity_is_supported() && ok;
  ok = invalid_timestamps_are_rejected() && ok;
  ok = end_to_end_synthetic_pal_fields_recover_delay() && ok;
  if (!ok) return 1;
  std::cout << "optical roi observer tests passed\n";
  return 0;
}
