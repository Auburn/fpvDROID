// Fixed-capacity orchestration for repeated optical loopback measurements.
#pragma once
#include "optical_correlation.h"
#include "optical_sequence.h"

namespace kp {
struct OpticalMetricSummary {
  OpticalCorrelationResult latest{};
  OpticalLatencySummary samples{};
};
struct OpticalSessionSummary {
  OpticalMetricSummary first_pixel{};
  OpticalMetricSummary full_frame{};
  size_t completed_runs = 0;
};

// Joins the deterministic emitter and two independent decoded-observation correlators.
// The caller supplies actual presentation timestamps and already-classified,
// ROI-validated observations. No clock conversion or dynamic allocation occurs here.
class OpticalLatencySession {
 public:
  OpticalLatencySession();
  OpticalLatencySession(OpticalTransitionSequence::Config sequence,
                        OpticalSequenceCorrelator::Config correlation);
  bool valid() const { return _valid; }
  OpticalSequenceStep next_step() { return _sequence.next(); }
  bool record_presented_transition(double presented_s, bool white);
  bool observe_first_pixel(double observed_s, bool white);
  bool observe_full_frame(double observed_s, bool white);
  bool finish_run();
  void begin_next_run(uint32_t seed);
  void clear();
  OpticalSessionSummary summary() const;
 private:
  OpticalSequenceCorrelator::Config _correlation_config{};
  OpticalTransitionSequence _sequence;
  OpticalSequenceCorrelator _first;
  OpticalSequenceCorrelator _full;
  OpticalLatencySamples<> _first_samples;
  OpticalLatencySamples<> _full_samples;
  size_t _completed_runs = 0;
  OpticalCorrelationResult _last_first{}, _last_full{};
  bool _valid = false;
  bool _finished = false;
  OpticalMetricSummary metric(const OpticalSequenceCorrelator &correlator,
                              const OpticalLatencySamples<> &samples) const;
};
}  // namespace kp
