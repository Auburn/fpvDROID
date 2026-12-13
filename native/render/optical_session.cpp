#include "optical_session.h"
namespace kp {
OpticalLatencySession::OpticalLatencySession()
    : OpticalLatencySession(OpticalTransitionSequence::Config{},
                            OpticalSequenceCorrelator::Config{}) {}
OpticalLatencySession::OpticalLatencySession(OpticalTransitionSequence::Config sequence,
                                             OpticalSequenceCorrelator::Config correlation)
    : _correlation_config(correlation), _sequence(sequence), _first(correlation),
      _full(correlation), _valid(_sequence.valid() && _first.valid_config() && _full.valid_config()) {}
bool OpticalLatencySession::record_presented_transition(double presented_s, bool white) {
  if (!_valid || _finished || !_first.add_transition(presented_s, white)) return false;
  if (!_full.add_transition(presented_s, white)) {
    _finished = true;
    return false;
  }
  return true;
}
bool OpticalLatencySession::observe_first_pixel(double observed_s, bool white) {
  return _valid && !_finished && _first.add_observation(observed_s, white);
}
bool OpticalLatencySession::observe_full_frame(double observed_s, bool white) {
  return _valid && !_finished && _full.add_observation(observed_s, white);
}
bool OpticalLatencySession::finish_run() {
  if (!_valid || _finished) return false;
  _finished = true;
  const auto first = _first.evaluate();
  const auto full = _full.evaluate();
  _last_first = first;
  _last_full = full;
  bool accepted = false;
  if (first.valid && _first_samples.add(first.delay_ms)) accepted = true;
  if (full.valid && _full_samples.add(full.delay_ms)) accepted = true;
  if (accepted) ++_completed_runs;
  return accepted;
}
void OpticalLatencySession::begin_next_run(uint32_t seed) {
  _sequence.reset(seed);
  _first.reset();
  _full.reset();
  _finished = false;
  _valid = _sequence.valid() && _first.valid_config() && _full.valid_config();
}
void OpticalLatencySession::clear() {
  _first_samples.clear();
  _full_samples.clear();
  _completed_runs = 0;
  _last_first = {};
  _last_full = {};
  begin_next_run(0x6d2b79f5u);
}
OpticalMetricSummary OpticalLatencySession::metric(
    const OpticalSequenceCorrelator &correlator,
    const OpticalLatencySamples<> &samples) const {
  OpticalMetricSummary out;
  out.latest = correlator.evaluate();
  out.samples = samples.summary();
  return out;
}
OpticalSessionSummary OpticalLatencySession::summary() const {
  OpticalSessionSummary out;
  out.first_pixel = metric(_first, _first_samples);
  out.full_frame = metric(_full, _full_samples);
  out.first_pixel.latest = _last_first;
  out.full_frame.latest = _last_full;
  out.completed_runs = _completed_runs;
  return out;
}
}  // namespace kp
