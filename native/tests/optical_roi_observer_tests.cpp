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
                           uint64_t decoder = 1, uint8_t flags = kGood) {
  kp::OpticalLineSample s;
  s.input_stream_generation = stream; s.decoder_instance_generation = decoder;
  s.field_sequence = field; s.picture_row = row; s.field_parity = 0; s.flags = flags;
  s.source_line_time_s = t; s.row_completion_time_s = t + 30e-6;
  s.luma.fill(luma);
  return s;
}
// Feeds one field; `change_row` is the first ROI row already showing `second` (132 = never).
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
  feed_field(o, 20, 3.0, 230, 230, 132, out);
  // Start field 21 so the baseline field is finalized and establishes the old state.
  o.push(line(21, 100, 230, 3.02), out);
  for (int r = 101; r < 132; ++r)
    o.push(line(21, r, r >= 116 ? 16 : 230, 3.02 + (r - 100) * 64e-6), out);
  if (!check(o.flush(out), "flush final field containing an in-field transition")) return false;
  return check(out.first_valid && !out.first_white && !out.full_valid &&
                   std::abs(out.first_time_s - (3.02 + 16 * 64e-6)) < 1e-9,
               "final mixed field retains line-quantized first-change evidence only");
}
bool flush_does_not_carry_image_state_into_next_capture() {
  kp::OpticalRoiObserver o(cfg());
  kp::OpticalRoiObservation out;
  for (int r = 100; r < 132; ++r)
    o.push(line(1, r, 230, 4.0 + (r - 100) * 64e-6), out);
  if (!o.flush(out) || !out.full_valid || !out.full_white) return false;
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
  feed_field(o, 2, 1.02, 230, 20, 116, out);  // rows 116.. turn black inside field 2
  if (!check(feed_field(o, 3, 1.04, 20, 20, 132, out), "field 2 finishes")) return false;
  if (!check(out.first_valid && !out.first_white &&
                 std::abs(out.first_time_s - (1.02 + 16 * 64e-6)) < 1e-9,
             "first change is the earliest row already in the new state")) return false;
  return check(!out.full_valid, "mixed field yields no full-ROI observation");
}
bool undecided_missing_and_flagged_rows_are_omitted() {
  kp::OpticalRoiObserver o(cfg());
  kp::OpticalRoiObservation out;
  feed_field(o, 1, 1.00, 128, 128, 132, out);  // mid-grey: inside hysteresis band
  feed_field(o, 2, 1.02, 230, 230, 132, out);
  if (!check(!out.full_valid && !out.first_valid, "undecided luminance is not guessed")) return false;
  if (!check(o.rejected_lines() == 32, "undecided rows are counted")) return false;
  kp::OpticalRoiObserver p(cfg());
  for (int r = 100; r < 120; ++r) p.push(line(1, r, 230, 1.0 + r * 1e-4), out);  // 20 of 32 rows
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
  feed_field(o, 3, 1.04, 230, 20, 116, out, 2, 5);  // new stream/decoder generation
  feed_field(o, 4, 1.06, 20, 20, 132, out, 2, 5);
  return check(o.generation_resets() >= 1 && !out.first_valid && !out.full_valid,
               "state is not carried across source/decoder generations");
}

bool mixed_or_unknown_field_parity_is_rejected() {
  kp::OpticalRoiObserver o(cfg());
  kp::OpticalRoiObservation out;
  feed_field(o, 1, 1.00, 230, 230, 132, out);
  // One row from the same field reports the opposite parity. The whole field must be poisoned,
  // rather than accepting the remaining 31 rows as a complete ROI.
  for (int r = 100; r < 132; ++r) {
    auto sample = line(2, r, 20, 1.02 + (r - 100) * 64e-6);
    sample.field_parity = (r == 115) ? 1 : 0;
    o.push(sample, out);
  }
  o.push(line(3, 100, 20, 1.04), out);
  if (!check(!out.first_valid && !out.full_valid, "mixed-parity field cannot produce a latency observation")) return false;
  kp::OpticalRoiObserver unknown(cfg());
  auto invalid = line(1, 100, 230, 1.0);
  invalid.field_parity = -1;
  unknown.push(invalid, out);
  unknown.push(line(2, 100, 230, 1.02), out);
  return check(!out.first_valid && !out.full_valid, "unknown field parity cannot produce a latency observation");
}


bool alternating_field_parity_is_supported() {
  kp::OpticalRoiObserver o(cfg());
  kp::OpticalRoiObservation out;
  for (int r = 100; r < 132; ++r) {
    auto sample = line(1, r, 230, 1.00 + (r - 100) * 64e-6);
    sample.field_parity = 0;
    o.push(sample, out);
  }
  for (int r = 100; r < 132; ++r) {
    auto sample = line(2, r, 230, 1.02 + (r - 100) * 64e-6);
    sample.field_parity = 1;  // PAL/NTSC interlaced fields alternate parity.
    o.push(sample, out);
  }
  o.push(line(3, 100, 230, 1.04), out);
  return check(out.full_valid && out.full_white && out.first_valid,
               "parity may alternate between fields while remaining consistent within each field");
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
  for (int r = 103; r < 132; ++r)
    o.push(line(1, r, 230, 1.00 + (r - 100) * 64e-6), out);
  o.push(line(2, 100, 230, 1.04), out);
  return check(o.rejected_lines() == 3 && !out.full_valid && !out.first_valid,
               "non-finite and reversed timestamps are rejected and do not count toward ROI coverage");
}

bool invalid_config_rejected() {
  auto c = cfg(); c.black_max = 200; c.white_min = 100;
  auto d = cfg(); d.bin_end = 40;
  auto e = cfg(); e.row_end = 5000;
  return check(!kp::OpticalRoiObserver(c).valid_config() && !kp::OpticalRoiObserver(d).valid_config() &&
               !kp::OpticalRoiObserver(e).valid_config(), "invalid hysteresis/bins/rows are rejected");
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
  ok = mixed_or_unknown_field_parity_is_rejected() && ok;
  ok = alternating_field_parity_is_supported() && ok;
  ok = invalid_config_rejected() && ok;
  ok = invalid_timestamps_are_rejected() && ok;
  ok = end_to_end_synthetic_pal_fields_recover_delay() && ok;
  if (!ok) return 1;
  std::cout << "optical roi observer tests passed\n";
  return 0;
}
