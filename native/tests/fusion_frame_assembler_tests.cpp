#include "fusion_frame_assembler.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <vector>

namespace {
bool check(bool ok, const char *what) {
  if (!ok) std::cerr << "FAIL: " << what << '\n';
  return ok;
}

kp::fusion::FusionRuntimeResult row(int index, bool pal = false, uint64_t sequence = 7) {
  kp::fusion::FusionRuntimeResult r{};
  r.output = kp::fusion::FusionRuntimeOutput::Fused;
  r.width = 4;
  r.pal = pal;
  r.field_parity = 0;
  r.field_sequence = sequence;
  r.picture_row = index;
  r.input_generation = 2;
  r.decoder_generation = 3;
  r.source_time_seconds = 1.0 + index * 0.000064;
  return r;
}

bool field_strips_match_decoder_batching_and_timestamps() {
  kp::fusion::FusionFieldAssembler assembler;
  assembler.prepare(4);
  std::array<uint32_t, 4> pixels{};
  std::vector<int> y0, y1;
  std::vector<kp::LineTimes> times;
  std::vector<std::vector<uint32_t>> snapshots;
  kp::FrameSink sink = [&](const kp::Frame &f) {
    y0.push_back(f.y0);
    y1.push_back(f.y1);
    times.push_back(f.times);
    const auto *p = reinterpret_cast<const uint32_t *>(f.data);
    snapshots.emplace_back(p, p + static_cast<size_t>(f.width) * f.height);
  };

  for (int i = 0; i < 32; ++i) {
    pixels.fill(0xff000000u | static_cast<uint32_t>(i + 1));
    if (!check(assembler.push(row(i), pixels.data(), sink), "accept first strip row")) return false;
    if (!check(y0.empty() == (i < 31), "publish only after a complete 32-row strip")) return false;
  }
  if (!check(y0 == std::vector<int>{0} && y1 == std::vector<int>{64},
             "first strip covers 32 field rows / 64 display rows")) return false;
  if (!check(std::abs(times[0].t_first - 1.0) < 1e-12 &&
             std::abs(times[0].t_last - (1.0 + 31 * 0.000064)) < 1e-9,
             "strip timestamps span its first and last decoded rows")) return false;
  if (!check(snapshots[0][0] == 0xff000001u &&
             snapshots[0][4 * 30] == 0xff000010u &&
             snapshots[0][4 * 31] == 0xff000010u &&
             snapshots[0][4 * 62] == 0xff000020u &&
             snapshots[0][4 * 63] == 0xff000020u,
             "strip preserves ordered rows and line-doubles each row")) return false;

  for (int i = 32; i < 242; ++i) {
    pixels.fill(0xff000000u | static_cast<uint32_t>(i + 1));
    if (!check(assembler.push(row(i), pixels.data(), sink), "accept remaining NTSC field rows")) return false;
  }
  if (!check(y0 == std::vector<int>{0, 64, 128, 192, 256, 320, 384, 448} &&
             y1 == std::vector<int>{64, 128, 192, 256, 320, 384, 448, 484},
             "strips are contiguous and final partial strip reaches frame bottom")) return false;
  if (!check(std::abs(times.back().t_first - (1.0 + 224 * 0.000064)) < 1e-9 &&
             std::abs(times.back().t_last - (1.0 + 241 * 0.000064)) < 1e-9,
             "final partial strip has correct first/last row timestamps")) return false;
  const auto &diag = assembler.diagnostics();
  if (!check(y0.size() == 8 && assembler.next_row() == 242,
             "NTSC field emits eight strips rather than one callback per row")) return false;
  return check(diag.accepted_rows == 242 && diag.published_batches == 8 &&
               diag.completed_fields == 1 && diag.rejected_rows == 0,
               "assembly diagnostics count accepted rows, published strips and completed fields");
}

bool source_switches_keep_one_logical_field_contiguous() {
  kp::fusion::FusionFieldAssembler assembler;
  assembler.prepare(4);
  std::array<uint32_t, 4> pixels{};
  int calls = 0;
  kp::FrameSink sink = [&](const kp::Frame &) { ++calls; };

  for (int i = 0; i < 242; ++i) {
    auto r = row(i, false, (i & 1) ? 501 : 101);
    // These are intentionally different: A and B own independent field counters and
    // decoder generations, but their matching row/parity belongs to one output field.
    r.decoder_generation = (i & 1) ? 202 : 102;
    pixels.fill(0xff000000u | static_cast<uint32_t>(i + 1));
    if (!check(assembler.push(r, pixels.data(), sink), "accept row across A/B source switch")) return false;
  }
  if (!check(calls == 8, "source-local identity changes do not tear a field")) return false;

  auto next = row(0, false, 777);
  next.field_parity = 1;
  next.decoder_generation = 303;
  if (!check(assembler.push(next, pixels.data(), sink), "accept next opposite-parity field")) return false;
  next.picture_row = 1;
  next.field_sequence = 778;
  next.decoder_generation = 404;
  return check(assembler.push(next, pixels.data(), sink),
               "continue next field across independent decoder identity");
}

bool reject_gaps_duplicates_and_mid_field_stream_generation_changes() {
  kp::fusion::FusionFieldAssembler assembler;
  assembler.prepare(4);
  std::array<uint32_t, 4> pixels{};
  kp::FrameSink sink = [](const kp::Frame &) {};
  if (!check(!assembler.push(row(1), pixels.data(), sink), "do not start from a partial field")) return false;
  if (!check(assembler.push(row(0), pixels.data(), sink), "start at row zero")) return false;
  auto duplicate_zero = row(0, false, 999);
  duplicate_zero.decoder_generation++;
  if (!check(!assembler.push(duplicate_zero, pixels.data(), sink),
             "reject duplicate row zero with unchanged field parity")) return false;
  if (!check(!assembler.push(row(1), pixels.data(), sink),
             "do not resume after duplicate row zero tore the field")) return false;
  auto next_field = row(0, false, 8);
  next_field.field_parity = 1;
  if (!check(assembler.push(next_field, pixels.data(), sink),
             "restart cleanly at the next opposite-parity field")) return false;
  auto changed = next_field;
  changed.picture_row = 1;
  changed.input_generation++;
  if (!check(!assembler.push(changed, pixels.data(), sink),
             "reject input stream generation change mid-field")) return false;
  if (!check(!assembler.push(row(1, false, 8), pixels.data(), sink),
             "do not resume the old field after a mid-field generation change")) return false;
  const auto &diag = assembler.diagnostics();
  return check(diag.accepted_rows == 2 && diag.rejected_rows == 5 &&
               diag.field_start_rejections == 4 && diag.row_order_rejections == 1 &&
               diag.invalid_rows == 0 && diag.aborted_fields == 2 && diag.last_reject == 2,
               "assembly diagnostics classify field-start and row-order rejection causes");
}

bool early_clean_boundary_counts_the_previous_partial_field_as_aborted() {
  kp::fusion::FusionFieldAssembler assembler;
  assembler.prepare(4);
  std::array<uint32_t, 4> pixels{};
  kp::FrameSink sink = [](const kp::Frame &) {};
  auto first = row(0);
  if (!check(assembler.push(first, pixels.data(), sink), "start first field")) return false;
  auto next = row(0);
  next.field_parity = 1;
  if (!check(assembler.push(next, pixels.data(), sink), "accept next field at clean row-zero boundary")) return false;
  if (!check(assembler.diagnostics().aborted_fields == 1 &&
             assembler.diagnostics().active_rows == 1 && !assembler.diagnostics().waiting_for_row_zero,
             "count the incomplete prior field as aborted while starting the new field")) return false;
  next.picture_row = 1;
  return check(assembler.push(next, pixels.data(), sink) &&
               assembler.diagnostics().accepted_rows == 3 &&
               assembler.diagnostics().completed_fields == 0,
               "continue assembling the new field after the boundary");
}

bool malformed_row_aborts_partial_field_and_requires_clean_restart() {
  kp::fusion::FusionFieldAssembler assembler;
  assembler.prepare(4);
  std::array<uint32_t, 4> pixels{};
  kp::FrameSink sink = [](const kp::Frame &) {};
  if (!check(assembler.push(row(0), pixels.data(), sink), "begin a field before malformed input")) return false;
  auto malformed = row(1);
  malformed.source_time_seconds = std::numeric_limits<double>::quiet_NaN();
  if (!check(!assembler.push(malformed, pixels.data(), sink), "reject malformed row timestamp")) return false;
  if (!check(assembler.diagnostics().active_rows == 0 &&
             assembler.diagnostics().waiting_for_row_zero &&
             assembler.diagnostics().aborted_fields == 1,
             "malformed row aborts the partial field and clears active-row state")) return false;
  if (!check(!assembler.push(row(1), pixels.data(), sink),
             "do not resume a field after malformed row")) return false;
  if (!check(assembler.push(row(0), pixels.data(), sink),
             "resume only from the next clean row-zero boundary")) return false;
  const auto &diag = assembler.diagnostics();
  if (!check(diag.invalid_rows == 1 && diag.rejected_rows == 2 &&
             diag.aborted_fields == 1 && diag.active_rows == 1 && !diag.waiting_for_row_zero,
             "malformed-row diagnostics preserve rejection and restart accounting")) return false;
  assembler.reset();
  return check(assembler.diagnostics().aborted_fields == 2 &&
               assembler.diagnostics().active_rows == 0 &&
               assembler.diagnostics().waiting_for_row_zero,
               "reset aborts an active partial field and requires a clean row-zero restart");
}

bool pal_uses_full_height_and_nine_batched_strips() {
  kp::fusion::FusionFieldAssembler assembler;
  assembler.prepare(4);
  std::array<uint32_t, 4> pixels{};
  int calls = 0, height = 0, last_y0 = -1, last_y1 = -1;
  kp::FrameSink sink = [&](const kp::Frame &f) {
    ++calls;
    height = f.height;
    last_y0 = f.y0;
    last_y1 = f.y1;
  };
  for (int i = 0; i < 288; ++i) {
    if (!check(assembler.push(row(i, true), pixels.data(), sink), "accept PAL field row")) return false;
  }
  return check(calls == 9 && height == 576 && last_y0 == 512 && last_y1 == 576,
               "PAL field emits nine strips and final strip reaches 576 lines");
}


bool smooth_lines_match_upper_and_lower_field_semantics() {
  std::array<uint32_t, 4> pixels{};
  std::vector<uint32_t> upper_rows;
  std::vector<int> upper_y0, upper_y1;
  kp::LineTimes upper_times{};
  kp::fusion::FusionFieldAssembler upper;
  upper.prepare(4);
  kp::FrameSink upper_sink = [&](const kp::Frame &f) {
    upper_y0.push_back(f.y0);
    upper_y1.push_back(f.y1);
    upper_times = f.times;
    const auto *p = reinterpret_cast<const uint32_t *>(f.data);
    upper_rows.assign(p, p + 4 * 3);
  };
  for (int i = 0; i <= 32; ++i) {
    auto r = row(i);
    r.field_parity = 1;  // upper field: own rows are even, interpolated rows are odd
    pixels.fill(i == 0 ? 0xff101010u : 0xff303030u);
    if (!check(upper.push(r, pixels.data(), upper_sink, true, true),
               "accept upper smooth field row")) return false;
    if (i < 32 && !check(upper_y1.empty(), "upper smooth strip waits for its following row")) return false;
  }
  if (!check(upper_y0 == std::vector<int>{0} && upper_y1 == std::vector<int>{65},
             "upper smooth strip waits one extra row and ends at line 65")) return false;
  if (!check(upper_rows.size() == 12 && upper_rows[0] == 0xff101010u &&
             upper_rows[4] == 0xff202020u && upper_rows[8] == 0xff303030u,
             "upper field keeps its own even lines and interpolates the odd line")) return false;
  if (!check(std::abs(upper_times.t_first - 1.0) < 1e-12 &&
             std::abs(upper_times.t_last - (1.0 + 32 * 0.000064)) < 1e-9,
             "upper smooth strip timestamps include the interpolation support row")) return false;

  std::vector<uint32_t> lower_rows;
  std::vector<int> lower_y1;
  kp::fusion::FusionFieldAssembler lower;
  lower.prepare(4);
  kp::FrameSink lower_sink = [&](const kp::Frame &f) {
    lower_y1.push_back(f.y1);
    const auto *p = reinterpret_cast<const uint32_t *>(f.data);
    lower_rows.assign(p, p + 4 * 4);
  };
  for (int i = 0; i < 32; ++i) {
    auto r = row(i);
    r.field_parity = 0;  // lower field: own rows are odd, interpolated rows are even
    pixels.fill(i == 0 ? 0xff303030u : 0xff101010u);
    if (!check(lower.push(r, pixels.data(), lower_sink, true, true),
               "accept lower smooth field row")) return false;
  }
  return check(lower_y1 == std::vector<int>{64} && lower_rows.size() == 16 &&
               lower_rows[0] == 0xff303030u && lower_rows[4] == 0xff303030u &&
               lower_rows[8] == 0xff202020u && lower_rows[12] == 0xff101010u,
               "lower field interpolates even lines and keeps its own odd lines");
}

bool backwards_source_timestamps_keep_video_but_invalidate_timing() {
  kp::fusion::FusionFieldAssembler assembler;
  assembler.prepare(4);
  std::array<uint32_t, 4> pixels{};
  int calls = 0;
  kp::LineTimes times{123.0, 456.0};
  kp::FrameSink sink = [&](const kp::Frame &f) {
    ++calls;
    times = f.times;
  };
  for (int i = 0; i < 242; ++i) {
    auto r = row(i);
    if (i == 0) r.source_time_seconds = 1.0;
    else if (i == 1) r.source_time_seconds = 1.1;
    else if (i == 2) r.source_time_seconds = 1.05;  // A/B fallback switched to an older arrival.
    else r.source_time_seconds = 1.05 + (i - 2) * 0.000064;
    if (!check(assembler.push(r, pixels.data(), sink, false),
               "keep valid display rows despite interleaved A/B arrival-time reversal")) return false;
  }
  return check(calls == 1 && times.t_first == 0.0 && times.t_last == 0.0,
               "publish the complete video field with unknown LineTimes after timing becomes non-monotonic");
}

bool full_frame_mode_waits_for_complete_field() {
  kp::fusion::FusionFieldAssembler assembler;
  assembler.prepare(4);
  std::array<uint32_t, 4> pixels{0xff010203u, 0xff040506u, 0xff070809u, 0xff0a0b0cu};
  int calls = 0, y0 = -1, y1 = -1;
  kp::LineTimes times{};
  kp::FrameSink sink = [&](const kp::Frame &f) {
    ++calls;
    y0 = f.y0;
    y1 = f.y1;
    times = f.times;
  };
  for (int i = 0; i < 241; ++i) {
    if (!check(assembler.push(row(i), pixels.data(), sink, false), "accept row in full-frame mode")) return false;
    if (!check(calls == 0, "do not publish partial field in full-frame mode")) return false;
  }
  if (!check(assembler.push(row(241), pixels.data(), sink, false), "complete full field")) return false;
  return check(calls == 1 && y0 == 0 && y1 == 484 &&
               std::abs(times.t_first - 1.0) < 1e-12 &&
               std::abs(times.t_last - (1.0 + 241 * 0.000064)) < 1e-9,
               "publish one complete frame with first/last row timestamps");
}
}  // namespace

int main() {
  if (!field_strips_match_decoder_batching_and_timestamps() ||
      !source_switches_keep_one_logical_field_contiguous() ||
      !reject_gaps_duplicates_and_mid_field_stream_generation_changes() ||
      !early_clean_boundary_counts_the_previous_partial_field_as_aborted() ||
      !malformed_row_aborts_partial_field_and_requires_clean_restart() ||
      !pal_uses_full_height_and_nine_batched_strips() ||
      !smooth_lines_match_upper_and_lower_field_semantics() ||
      !backwards_source_timestamps_keep_video_but_invalidate_timing() ||
      !full_frame_mode_waits_for_complete_field()) return 1;
  std::cout << "Fusion frame assembler tests passed\n";
  return 0;
}
