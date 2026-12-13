#include "optical_correlation.h"

#include <algorithm>
#include <cmath>

namespace kp {
namespace {
bool finite(double v) { return std::isfinite(v); }
}

OpticalSequenceCorrelator::OpticalSequenceCorrelator()
    : OpticalSequenceCorrelator(Config{}) {}

OpticalSequenceCorrelator::OpticalSequenceCorrelator(Config config) : _cfg(config) {
  const unsigned range_ms = config.max_delay_ms >= config.min_delay_ms
      ? static_cast<unsigned>(config.max_delay_ms - config.min_delay_ms) : 0u;
  const unsigned candidates = config.delay_step_ms
      ? (range_ms / config.delay_step_ms) + 1u : 0u;
  const unsigned candidate_span = candidates ? (candidates - 1u) * config.delay_step_ms : 0u;
  _config_valid = candidate_span > 2u * config.peak_exclusion_ms &&
                  config.delay_step_ms > 0 && candidates > 1 && candidates <= 4096 &&
                  config.min_samples >= 2 && config.min_samples <= kMaxObservations &&
                  finite(config.min_agreement) && config.min_agreement >= 0.5 &&
                  config.min_agreement <= 1.0 &&
                  finite(config.min_peak_margin) && config.min_peak_margin >= 0 &&
                  config.min_peak_margin <= 1.0;
}

void OpticalSequenceCorrelator::reset() {
  _transition_count = 0;
  _observation_count = 0;
}

bool OpticalSequenceCorrelator::add_transition(double presented_s, bool white) {
  if (!_config_valid || !finite(presented_s) || presented_s <= 0 ||
      _transition_count == kMaxTransitions) return false;
  if (_transition_count) {
    const Event &last = _transitions[_transition_count - 1];
    if (presented_s <= last.time_s || white == last.white) return false;
  }
  _transitions[_transition_count++] = {presented_s, white};
  return true;
}

bool OpticalSequenceCorrelator::add_observation(double observed_s, bool white) {
  if (!_config_valid || !finite(observed_s) || observed_s <= 0 ||
      _observation_count == kMaxObservations) return false;
  if (_observation_count && observed_s <= _observations[_observation_count - 1].time_s)
    return false;
  _observations[_observation_count++] = {observed_s, white};
  return true;
}

OpticalCorrelationResult OpticalSequenceCorrelator::evaluate() const {
  OpticalCorrelationResult out;
  if (!_config_valid || _transition_count < 2) return out;

  const double min_delay_s = _cfg.min_delay_ms / 1000.0;
  const double max_delay_s = _cfg.max_delay_ms / 1000.0;
  // Restrict observations to the interval covered by the emitted sequence for every
  // candidate delay. Every candidate therefore gets exactly the same sample population.
  const double first_usable = _transitions[0].time_s + max_delay_s;
  const double last_usable = _transitions[_transition_count - 1].time_s + min_delay_s;

  size_t first = 0;
  while (first < _observation_count && _observations[first].time_s < first_usable) ++first;
  size_t last = first;
  while (last < _observation_count && _observations[last].time_s <= last_usable) ++last;
  const size_t sample_count = last - first;
  if (sample_count < _cfg.min_samples) return out;

  const unsigned candidate_count =
      (static_cast<unsigned>(_cfg.max_delay_ms - _cfg.min_delay_ms) / _cfg.delay_step_ms) + 1u;
  double best_score = -1;
  int best_delay = -1;
  std::array<double, 4096> scores{};
  for (unsigned c = 0; c < candidate_count; ++c) {
    const int delay_ms = _cfg.min_delay_ms + static_cast<int>(c * _cfg.delay_step_ms);
    const double delay_s = delay_ms / 1000.0;
    size_t matches = 0;
    size_t event = 0;
    for (size_t i = first; i < last; ++i) {
      const double source_time = _observations[i].time_s - delay_s;
      // Both ends of the observation window are chosen so every candidate maps inside
      // the recorded transition interval. Observations are monotonic, so one forward
      // cursor replaces a binary search for every sample.
      while (event + 1 < _transition_count &&
             _transitions[event + 1].time_s <= source_time) ++event;
      if (_transitions[event].time_s <= source_time &&
          _transitions[event].white == _observations[i].white) ++matches;
    }
    const double score = static_cast<double>(matches) / sample_count;
    scores[c] = score;
    if (score > best_score) {
      best_score = score;
      best_delay = delay_ms;
    }
  }

  if (best_delay < 0) return out;
  // A field- or line-quantized observation stream can produce a flat top across
  // adjacent delay candidates. Choosing the first candidate biases the estimate
  // early by up to half that plateau; report its midpoint instead.
  const unsigned best_index = static_cast<unsigned>(best_delay - _cfg.min_delay_ms) / _cfg.delay_step_ms;
  unsigned plateau_end = best_index;
  while (plateau_end + 1 < candidate_count &&
         std::abs(scores[plateau_end + 1] - best_score) <= 1e-12)
    ++plateau_end;
  const double plateau_end_ms = _cfg.min_delay_ms + plateau_end * _cfg.delay_step_ms;
  const double selected_delay_ms = (best_delay + plateau_end_ms) * 0.5;
  double second_score = -1;
  for (unsigned c = 0; c < candidate_count; ++c) {
    const int delay_ms = _cfg.min_delay_ms + static_cast<int>(c * _cfg.delay_step_ms);
    if (std::abs(delay_ms - selected_delay_ms) <= _cfg.peak_exclusion_ms) continue;
    second_score = std::max(second_score, scores[c]);
  }
  const double margin = second_score < 0 ? 1.0 : best_score - second_score;
  out.samples = sample_count;
  out.delay_ms = selected_delay_ms;
  out.agreement = best_score;
  out.peak_margin = margin;
  out.ambiguous = best_score >= _cfg.min_agreement && margin < _cfg.min_peak_margin;
  out.valid = best_score >= _cfg.min_agreement && margin >= _cfg.min_peak_margin;
  return out;
}

}  // namespace kp
