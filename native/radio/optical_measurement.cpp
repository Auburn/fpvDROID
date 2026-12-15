#include "optical_measurement.h"

namespace kp {

OpticalMeasurement::OpticalMeasurement(Config config)
    : _roi(config.roi), _seed(config.seed), _initial_seed(config.seed) {
  _session.begin_next_run(_seed);
}

void OpticalMeasurement::next_run() {
  // The Android target mirrors OpticalTransitionSequence's xorshift32 generator. Keep the
  // seed stable so every bounded run starts with the same reproducible state sequence.
  _session.begin_next_run(_seed);
  _roi.reset();
  _pending_field_valid = false;
  _presentation_source_set = false;
  _presentation_source_fence = false;
  _presentation_source_mismatch = false;
  _seen_generation_resets = _roi.generation_resets();
}

bool OpticalMeasurement::record_presented(double presented_s, bool white, bool present_fence) {
  if (_presentation_source_mismatch) {
    ++_stats.transitions_rejected;
    return false;
  }
  if (!_presentation_source_set) {
    _presentation_source_set = true;
    _presentation_source_fence = present_fence;
  } else if (_presentation_source_fence != present_fence) {
    // Never correlate a run that mixes SurfaceFlinger present-fence timestamps with
    // HWUI commit proxies: their systematic offset is not stable or interchangeable.
    _presentation_source_mismatch = true;
    _session.begin_next_run(_seed);
    _roi.reset();
    _pending_field_valid = false;
    ++_stats.transitions_rejected;
    return false;
  }
  const bool ok = _session.record_presented_transition(presented_s, white);
  ++(ok ? _stats.transitions_recorded : _stats.transitions_rejected);
  return ok;
}

void OpticalMeasurement::push_line(const OpticalLineSample &line) {
  if (!valid()) return;
  ++_stats.lines_in;
  OpticalRoiObservation obs;
  const bool field_done = _roi.push(line, obs);
  if (_roi.generation_resets() != _seen_generation_resets) {
    // A source restart invalidates both correlators and any half-frame awaiting its opposite field.
    ++_stats.invalidated_runs;
    _session.begin_next_run(_seed);
    _pending_field_valid = false;
    _seen_generation_resets = _roi.generation_resets();
    return;
  }
  if (field_done) consume_observation(obs);
}

void OpticalMeasurement::consume_observation(const OpticalRoiObservation &obs) {
  if (obs.first_valid) {
    if (_session.observe_first_pixel(obs.first_time_s, obs.first_white)) ++_stats.first_observations;
    else ++_stats.rejected_observations;
  }

  if (!obs.full_valid || (obs.field_parity != 0 && obs.field_parity != 1)) {
    _pending_field_valid = false;
    return;
  }

  // A reconstructed frame is complete only after two adjacent, complete fields with
  // opposite parity and the same target state. Never pair across a dropped/invalid field,
  // source restart, sequence gap, or a target transition between fields.
  const bool adjacent = _pending_field_valid &&
      _pending_stream == obs.stream_generation &&
      _pending_decoder == obs.decoder_generation &&
      _pending_sequence != UINT64_MAX && obs.field_sequence == _pending_sequence + 1 &&
      _pending_parity != obs.field_parity;
  const bool same_state = adjacent && _pending_white == obs.full_white;
  if (same_state) {
    const double completed_s = obs.full_time_s > _pending_completion_s
        ? obs.full_time_s : _pending_completion_s;
    if (_session.observe_full_frame(completed_s, obs.full_white)) ++_stats.full_observations;
    else ++_stats.rejected_observations;
    _pending_field_valid = false;  // non-overlapping pairs: each field contributes once
    return;
  }

  // This field can be the first half of a new pair. A same-parity or non-adjacent
  // previous field is discarded; this field becomes the new candidate.
  _pending_field_valid = true;
  _pending_stream = obs.stream_generation;
  _pending_decoder = obs.decoder_generation;
  _pending_sequence = obs.field_sequence;
  _pending_parity = obs.field_parity;
  _pending_white = obs.full_white;
  _pending_completion_s = obs.full_time_s;
}

bool OpticalMeasurement::finish_run() {
  if (_presentation_source_mismatch) {
    // Do not let a previous successful run masquerade as the result of this rejected run.
    _last_first = {};
    _last_full = {};
    next_run();
    return false;
  }
  // The observer normally emits a field when the next field begins. At the end of a
  // bounded PRBS sequence there may be no next field, so finalize and consume the tail
  // before evaluating either correlator.
  OpticalRoiObservation final_observation;
  if (_roi.flush(final_observation)) consume_observation(final_observation);
  const bool accepted = _session.finish_run();
  const auto completed = _session.summary();
  _last_first = completed.first_pixel.latest;
  _last_full = completed.full_frame.latest;
  next_run();
  return accepted;
}

void OpticalMeasurement::abort_run() { next_run(); }

void OpticalMeasurement::clear() {
  _seed = _initial_seed;
  _session.clear();
  _session.begin_next_run(_seed);
  _roi.reset();
  _pending_field_valid = false;
  _presentation_source_set = false;
  _presentation_source_fence = false;
  _presentation_source_mismatch = false;
  _stats = {};
  _last_first = {};
  _last_full = {};
  _seen_generation_resets = _roi.generation_resets();
}

OpticalSessionSummary OpticalMeasurement::summary() const {
  auto out = _session.summary();
  out.first_pixel.latest = _last_first;
  out.full_frame.latest = _last_full;
  return out;
}

}  // namespace kp
