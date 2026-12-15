#include "fusion_line_runtime.h"

#include <cmath>
#include <cstring>
#include <limits>

namespace kp::fusion {

FusionLineRuntime::FusionLineRuntime(FusionClockCalibration a_to_b,
                                     FusionRuntimeConfig config)
    : _a_to_b(a_to_b), _live_clock(), _use_live_clock_lock(!a_to_b.valid), _config(config),
      _pairer(_a, _b, a_to_b, config.pairing), _selector(config.selector) {
  // A malformed timing policy must fail closed rather than turn fallback into an unbounded wait.
  if (!std::isfinite(_config.max_pair_wait_seconds) || _config.max_pair_wait_seconds < 0)
    _config.max_pair_wait_seconds = 0.003;
  if (!std::isfinite(_config.max_single_age_seconds) || _config.max_single_age_seconds <= 0)
    _config.max_single_age_seconds = 0.050;
  // Reserve selector state before the first decoder callback can be processed.
  _selector.prepare(kFusionLineMaxWidth);
}

FusionLineRuntime::Candidate FusionLineRuntime::candidate(
    const FusionLineRecord *row, double now) const noexcept {
  Candidate out{};
  if (!row || !row->valid || row->width <= 0 || row->width > kFusionLineMaxWidth ||
      !row->samples_valid || !row->hsync_locked || row->holdover ||
      !std::isfinite(row->completion_time_s) || !std::isfinite(now)) return out;

  const double completion = row->arrival_time_s;  // common host clock, independent of source clock calibration
  if (!std::isfinite(completion) || completion > now) return out;
  const double age = now - completion;
  if (age > _config.max_single_age_seconds) return out;
  out.row = row;
  out.common_completion_time = completion;
  out.valid = true;
  return out;
}

bool FusionLineRuntime::copy_candidate(const Candidate &c, std::span<uint32_t> output,
                                       FusionRuntimeResult &result,
                                       FusionRuntimeOutput source) noexcept {
  if (!c.valid || !c.row || output.size() < static_cast<std::size_t>(c.row->width)) return false;
  std::copy_n(c.row->pixels.begin(), c.row->width, output.begin());
  result.output = source;
  result.width = c.row->width;
  result.source_age_seconds = 0;  // filled by process()'s caller-time check below
  result.pal = c.row->pal;
  result.field_parity = c.row->field_parity;
  result.field_sequence = c.row->field_sequence;
  result.picture_row = c.row->picture_row;
  result.input_generation = c.row->input_generation;
  result.decoder_generation = c.row->decoder_generation;
  result.source_time_seconds = c.row->arrival_time_s;  // single-source output time is always host-monotonic
  return true;
}

void FusionLineRuntime::record_contribution(double now_seconds, uint64_t a_pixels,
                                                   uint64_t b_pixels) noexcept {
  if (!std::isfinite(now_seconds) || now_seconds < 0.0) return;
  constexpr int64_t kBuckets = static_cast<int64_t>(kContributionBuckets);
  const int64_t slot = static_cast<int64_t>(std::floor(now_seconds * 100.0));
  const int64_t oldest_slot = slot - (kBuckets - 1);
  if (_next_contribution_slot < 0) _next_contribution_slot = std::max<int64_t>(0, oldest_slot);
  while (_next_contribution_slot < oldest_slot) {
    auto &expired = _contribution_buckets[static_cast<std::size_t>(_next_contribution_slot % kBuckets)];
    if (expired.slot == _next_contribution_slot) {
      _diagnostics.window_a_pixels -= expired.a_pixels;
      _diagnostics.window_b_pixels -= expired.b_pixels;
      expired = ContributionBucket{};
    }
    ++_next_contribution_slot;
  }
  auto &bucket = _contribution_buckets[static_cast<std::size_t>(slot % kBuckets)];
  if (bucket.slot != slot) {
    // Normally the expiry loop has already cleared this slot. Keep the totals sound if
    // the monotonic clock advances by more than one full window between calls.
    if (bucket.slot >= 0) {
      _diagnostics.window_a_pixels -= bucket.a_pixels;
      _diagnostics.window_b_pixels -= bucket.b_pixels;
    }
    bucket = ContributionBucket{slot, 0, 0};
  }
  bucket.a_pixels += a_pixels;
  bucket.b_pixels += b_pixels;
  _diagnostics.window_a_pixels += a_pixels;
  _diagnostics.window_b_pixels += b_pixels;
}

FusionRuntimeResult FusionLineRuntime::fallback(double now, std::span<uint32_t> output,
                                                bool force, uint64_t expected_a_epoch,
                                                uint64_t expected_b_epoch) noexcept {
  FusionRuntimeResult result{};
  const auto *ra = _a.front();
  const auto *rb = _b.front();
  const auto discard_unusable = [&](const FusionLineRecord *row,
                                    FusionLineQueue<kQueueCapacity> &queue) {
    if (!row) return;
    const bool malformed = !row->valid || row->width <= 0 ||
        row->width > kFusionLineMaxWidth || !row->samples_valid ||
        !row->hsync_locked || row->holdover || !std::isfinite(row->completion_time_s);
    const double completion = row->arrival_time_s;  // age is measured in the host clock, never a receiver-local clock
    // Keep future rows until their timestamp enters the current clock domain. Permanently
    // unusable or expired rows are removed so they cannot pin newer rows behind them.
    if (malformed || !std::isfinite(completion) || now - completion > _config.max_single_age_seconds) {
      queue.pop();
      ++_diagnostics.stale_fallback_rejections;
    }
  };
  discard_unusable(ra, _a);
  discard_unusable(rb, _b);
  ra = _a.front();
  rb = _b.front();
  const Candidate a = candidate(ra, now);
  const Candidate b = candidate(rb, now);

  if (!force) {
    // Give the other independent decoder a short bounded opportunity to complete its row.
    // The source timestamps are not compared here; only calibrated completion times are.
    double oldest = std::numeric_limits<double>::infinity();
    if (a.valid) oldest = std::min(oldest, a.common_completion_time);
    if (b.valid) oldest = std::min(oldest, b.common_completion_time);
    if (!std::isfinite(oldest) || now - oldest < _config.max_pair_wait_seconds) return result;
  }

  if (!a.valid && !b.valid) {
    if (ra || rb) ++_diagnostics.stale_fallback_rejections;
    return result;
  }

  const bool choose_a = a.valid && (!b.valid || a.common_completion_time >= b.common_completion_time);
  const Candidate &chosen = choose_a ? a : b;
  const auto source = choose_a ? FusionRuntimeOutput::SingleA : FusionRuntimeOutput::SingleB;
  if (output.size() < static_cast<std::size_t>(chosen.row->width) ||
      !copy_candidate(chosen, std::span<uint32_t>(_staging), result, source)) return {};
  // The row pointer is borrowed from an SPSC slot. Stage it first, then consume only
  // if neither producer crossed a generation boundary during the copy.
  if (_a.generation_epoch() != expected_a_epoch || _b.generation_epoch() != expected_b_epoch)
    return {};
  auto &queue = choose_a ? _a : _b;
  if (!queue.pop_if_generation_epoch(choose_a ? expected_a_epoch : expected_b_epoch) ||
      _a.generation_epoch() != expected_a_epoch || _b.generation_epoch() != expected_b_epoch)
    return {};
  std::copy_n(_staging.begin(), result.width, output.begin());
  result.source_age_seconds = now - chosen.common_completion_time;
  if (choose_a) {
    ++_diagnostics.fallback_a_rows;
    _diagnostics.fallback_a_pixels += static_cast<uint64_t>(result.width);
  } else {
    ++_diagnostics.fallback_b_rows;
    _diagnostics.fallback_b_pixels += static_cast<uint64_t>(result.width);
  }
  record_contribution(now, choose_a ? static_cast<uint64_t>(result.width) : 0,
                      choose_a ? 0 : static_cast<uint64_t>(result.width));
  return result;
}

FusionRuntimeResult FusionLineRuntime::process(double now, std::span<uint32_t> output) noexcept {
  record_contribution(now, 0, 0);  // expire old samples even when this call emits no row
  FusionRuntimeResult none{};
  if (!std::isfinite(now) || output.empty()) {
    ++_diagnostics.no_output_rows;
    return none;
  }

  const uint64_t process_a_epoch = _a.generation_epoch();
  const uint64_t process_b_epoch = _b.generation_epoch();

  if (_use_live_clock_lock) {
  // A receiver restart invalidates the learned time mapping as well as queued rows.
  // Flush both sides before attempting to learn from the new stream generations.
  const uint64_t a_epoch = process_a_epoch;
  const uint64_t b_epoch = process_b_epoch;
  if (a_epoch != _clock_a_epoch || b_epoch != _clock_b_epoch) {
    _clock_a_epoch = a_epoch;
    _clock_b_epoch = b_epoch;
    _live_clock.reset();
    _a.clear_consumer();
    _b.clear_consumer();
  }
  // Acquire the mapping from corresponding completed rows. During acquisition these
  // rows are training data only, so no output is emitted using an assumed offset.
  auto live_calibration = _live_clock.calibration(now);
  if (!live_calibration.valid) {
    const auto *a_head = _a.front();
    const auto *b_head = _b.front();
    if (a_head && b_head) {
      const bool same_identity = a_head->pal == b_head->pal &&
          a_head->field_parity == b_head->field_parity &&
          a_head->picture_row == b_head->picture_row &&
          a_head->pal_v_switched == b_head->pal_v_switched &&
          a_head->width == b_head->width;
      if (same_identity) {
        if (_live_clock.observe(*a_head, *b_head, now)) ++_diagnostics.clock_observations;
        else ++_diagnostics.clock_rejections;
        // Until the relative source-clock mapping is trustworthy, never pass these
        // timestamps to the pairer. Still advance both matching queue heads together:
        // publishing only one and popping only that lane would permanently offset the
        // queues, so subsequent rows could no longer train the clock estimator.
        live_calibration = _live_clock.calibration(now);
        if (!live_calibration.valid) {
          // A callback timestamp in the future is not stale; wait for the host clock
          // to catch up rather than dropping a row that may become eligible.
          if (a_head->arrival_time_s > now || b_head->arrival_time_s > now) return none;
          const Candidate a = candidate(a_head, now);
          const Candidate b = candidate(b_head, now);
          const bool choose_a = a.valid && (!b.valid || a.common_completion_time >= b.common_completion_time);
          const Candidate &chosen = choose_a ? a : b;
          FusionRuntimeResult result{};
          const bool copied = chosen.valid && copy_candidate(
              chosen, std::span<uint32_t>(_staging), result,
              choose_a ? FusionRuntimeOutput::SingleA : FusionRuntimeOutput::SingleB);
          // Consume corresponding rows even when neither decoder is display-eligible
          // (for example, while horizontal sync is still acquiring). The clock estimator
          // deliberately rejects unlocked rows; retaining them would pin both SPSC queues
          // and prevent later locked rows from reaching the estimator.
          if (_a.generation_epoch() != process_a_epoch ||
              _b.generation_epoch() != process_b_epoch ||
              !_a.pop_if_generation_epoch(process_a_epoch) ||
              !_b.pop_if_generation_epoch(process_b_epoch) ||
              _a.generation_epoch() != process_a_epoch ||
              _b.generation_epoch() != process_b_epoch) {
            ++_diagnostics.no_output_rows;
            return none;
          }
          if (!copied) {
            ++_diagnostics.no_output_rows;
            return none;
          }
          std::copy_n(_staging.begin(), result.width, output.begin());
          result.source_age_seconds = now - chosen.common_completion_time;
          if (choose_a) {
            ++_diagnostics.fallback_a_rows;
            _diagnostics.fallback_a_pixels += static_cast<uint64_t>(result.width);
          } else {
            ++_diagnostics.fallback_b_rows;
            _diagnostics.fallback_b_pixels += static_cast<uint64_t>(result.width);
          }
          record_contribution(now, choose_a ? static_cast<uint64_t>(result.width) : 0,
                              choose_a ? 0 : static_cast<uint64_t>(result.width));
          return result;
        }
      } else {
        ++_diagnostics.clock_rejections;
        if (a_head->pal == b_head->pal &&
            a_head->field_parity == b_head->field_parity &&
            a_head->picture_row != b_head->picture_row) {
          if (a_head->picture_row < b_head->picture_row) _a.pop(); else _b.pop();
        } else {
          _a.pop();
          _b.pop();
        }
      }
    }
    live_calibration = _live_clock.calibration(now);
  } else {
    // Keep the estimator live after acquisition. Observe a new compatible head pair
    // without removing it; the normal pairer still owns output consumption. The
    // estimator's monotonic timestamp/interval gates prevent duplicate or over-rate
    // samples from entering its fixed-size fit window.
    const auto *a_head = _a.front();
    const auto *b_head = _b.front();
    if (a_head && b_head &&
        a_head->pal == b_head->pal &&
        a_head->field_parity == b_head->field_parity &&
        a_head->picture_row == b_head->picture_row &&
        a_head->pal_v_switched == b_head->pal_v_switched &&
        a_head->width == b_head->width) {
      if (_live_clock.observe(*a_head, *b_head, now)) ++_diagnostics.clock_observations;
    }
    live_calibration = _live_clock.calibration(now);
  }
  if (!live_calibration.valid && _a.front() && !_b.front()) {
    // The A decoder can finish before B's callback is consumed. Hold its bounded queue
    // briefly, then use host callback-arrival time for freshness; this does not assume
    // that the receiver-local source clocks are shared or phase coherent.
    const auto *a_head = _a.front();
    const double age = now - a_head->arrival_time_s;
    if (!std::isfinite(age) || age < _config.max_pair_wait_seconds) return none;
    auto result = fallback(now, output, true, process_a_epoch, process_b_epoch);
    if (result.output == FusionRuntimeOutput::None) ++_diagnostics.no_output_rows;
    return result;
  }
  if (!live_calibration.valid) {
    // Never compare an expired/uncalibrated A source clock with B's. Clear the old
    // transform; fallback() uses host callback arrivals until a new mapping is valid.
    _a_to_b = {};
    _pairer.set_clock_calibration({});
    _diagnostics.last_clock_offset_s = 0;
    _diagnostics.last_clock_drift_ppm = 0;
    _diagnostics.last_clock_uncertainty_s = std::numeric_limits<double>::infinity();
    auto result = fallback(now, output, true, process_a_epoch, process_b_epoch);
    if (result.output == FusionRuntimeOutput::None) ++_diagnostics.no_output_rows;
    return result;
  }
  _a_to_b = live_calibration;
  _pairer.set_clock_calibration(live_calibration);

  } else {
    _pairer.set_clock_calibration(_a_to_b);
  }

  if (_a_to_b.valid) {
    _diagnostics.last_clock_offset_s = _a_to_b.offset_s;
    _diagnostics.last_clock_drift_ppm = _a_to_b.drift_ppm;
    _diagnostics.last_clock_uncertainty_s = _a_to_b.uncertainty_s;
  }

  FusionLinePair pair{};
  const auto status = _pairer.next(now, pair);
  if (status == FusionPairStatus::Pair) {
    FusionLineProcessResult processed{};
    const bool fused = register_score_and_fuse_pair(
        pair, now, _config.quality, _config.registration, _selector, _workspace,
        std::span<uint32_t>(_staging), processed);
    _diagnostics.last_registration_valid = processed.registration_valid;
    _diagnostics.last_registration_confidence = processed.registration_confidence;
    _diagnostics.last_registration_error = processed.registration_error;

    // If registration/quality fails, stage the freshest eligible member as the safe fallback.
    Candidate a = candidate(pair.a, now);
    Candidate b = candidate(pair.b, now);
    const bool choose_a = a.valid && (!b.valid || a.common_completion_time >= b.common_completion_time);
    const Candidate &chosen = choose_a ? a : b;
    _diagnostics.last_clock_offset_s = _a_to_b.offset_s;
    _diagnostics.last_clock_drift_ppm = _a_to_b.drift_ppm;
    _diagnostics.last_clock_uncertainty_s = _a_to_b.uncertainty_s;
    _diagnostics.last_pair_skew_s = pair.skew_s;
    _diagnostics.maximum_absolute_pair_skew_s = std::max(
        _diagnostics.maximum_absolute_pair_skew_s, std::abs(pair.skew_s));
    _diagnostics.last_pair_age_a_s = now - pair.a->arrival_time_s;
    _diagnostics.last_pair_age_b_s = now - pair.b->arrival_time_s;
    if (pair.a->holdover || pair.b->holdover) ++_diagnostics.holdover_rejections;
    if (!fused && chosen.valid) {
      std::copy_n(chosen.row->pixels.begin(), chosen.row->width, _staging.begin());
    }

    // Queue slots become producer-owned as soon as consume_pair() returns. Stage every
    // pixel and metadata field while the borrowed row pointers are still valid, then release
    // the pair and publish only if the generation boundary remained stable.
    if (fused) {
      const int width = pair.a->width;
      if (output.size() < static_cast<std::size_t>(width) ||
          processed.overlap_x_a < 0 ||
          processed.overlap_x_a + processed.output_width > width) {
        if (!_pairer.consume_pair()) ++_diagnostics.pair_rejections;
        ++_diagnostics.no_output_rows;
        return none;
      }
      // Preserve the full decoder width. The registered overlap replaces its aligned region;
      // the non-overlap margins remain from A rather than cropping the FrameSink geometry.
      std::copy_n(pair.a->pixels.begin(), width, output.begin());
      std::copy_n(_staging.begin(), processed.output_width,
                  output.begin() + processed.overlap_x_a);
      FusionRuntimeResult result{};
      result.output = FusionRuntimeOutput::Fused;
      result.width = width;
      result.pal = pair.b->pal;
      result.field_parity = pair.b->field_parity;
      result.field_sequence = pair.b->field_sequence;
      result.picture_row = pair.b->picture_row;
      result.input_generation = pair.b->input_generation;
      result.decoder_generation = pair.b->decoder_generation;
      result.source_time_seconds = std::max(pair.a->arrival_time_s, pair.b->arrival_time_s);
      result.fusion = processed;
      if (!_pairer.consume_pair()) {
        ++_diagnostics.pair_rejections;
        ++_diagnostics.no_output_rows;
        return none;
      }
      ++_diagnostics.fused_rows;
      // The unregistered margins are copied from A; the overlap is attributed using
      // the selector's actual region decisions, not a synthetic A/B split.
      const uint64_t overlap = static_cast<uint64_t>(processed.output_width);
      const uint64_t full_width = static_cast<uint64_t>(width);
      const uint64_t margins_from_a = full_width > overlap ? full_width - overlap : 0;
      _diagnostics.fused_a_pixels += static_cast<uint64_t>(processed.selected_a_pixels) + margins_from_a;
      _diagnostics.fused_b_pixels += static_cast<uint64_t>(processed.selected_b_pixels);
      record_contribution(now,
          static_cast<uint64_t>(processed.selected_a_pixels) + margins_from_a,
          static_cast<uint64_t>(processed.selected_b_pixels));
      return result;
    }

    ++_diagnostics.registration_rejections;
    ++_diagnostics.registration_fallbacks;
    if (chosen.valid && output.size() >= static_cast<std::size_t>(chosen.row->width)) {
      const int width = chosen.row->width;
      std::copy_n(_staging.begin(), width, output.begin());
      FusionRuntimeResult result{};
      result.output = choose_a ? FusionRuntimeOutput::SingleA : FusionRuntimeOutput::SingleB;
      result.width = width;
      result.source_age_seconds = now - chosen.common_completion_time;
      result.pal = chosen.row->pal;
      result.field_parity = chosen.row->field_parity;
      result.field_sequence = chosen.row->field_sequence;
      result.picture_row = chosen.row->picture_row;
      result.input_generation = chosen.row->input_generation;
      result.decoder_generation = chosen.row->decoder_generation;
      // FrameSink timestamps use the common host clock for both fused and single-source rows.
      result.source_time_seconds = chosen.row->arrival_time_s;
      if (!_pairer.consume_pair()) {
        ++_diagnostics.pair_rejections;
        ++_diagnostics.no_output_rows;
        return none;
      }
      if (choose_a) {
        ++_diagnostics.fallback_a_rows;
        _diagnostics.fallback_a_pixels += static_cast<uint64_t>(chosen.row->width);
      } else {
        ++_diagnostics.fallback_b_rows;
        _diagnostics.fallback_b_pixels += static_cast<uint64_t>(chosen.row->width);
      }
      record_contribution(now, choose_a ? static_cast<uint64_t>(chosen.row->width) : 0,
                          choose_a ? 0 : static_cast<uint64_t>(chosen.row->width));
      return result;
    }
    if (!_pairer.consume_pair()) ++_diagnostics.pair_rejections;
    ++_diagnostics.no_output_rows;
    return none;
  }

  if (status == FusionPairStatus::DroppedMismatch) ++_diagnostics.mismatch_rejections;
  else if (status == FusionPairStatus::DroppedSkew) ++_diagnostics.skew_rejections;
  else if (status == FusionPairStatus::InvalidClock) ++_diagnostics.invalid_clock_rejections;
  if (status != FusionPairStatus::NeedMore) ++_diagnostics.pair_rejections;
  const auto *a_head = _a.front();
  const auto *b_head = _b.front();
  auto result = fallback(now, output, status != FusionPairStatus::NeedMore, process_a_epoch, process_b_epoch);
  if (result.output != FusionRuntimeOutput::None && status == FusionPairStatus::NeedMore)
    ++_diagnostics.fallback_wait_expiries;
  if (result.output == FusionRuntimeOutput::None && status != FusionPairStatus::NeedMore && (a_head || b_head))
    ++_diagnostics.fallback_without_eligible_source;
  if (result.output == FusionRuntimeOutput::None) ++_diagnostics.no_output_rows;
  return result;
}

}  // namespace kp::fusion
