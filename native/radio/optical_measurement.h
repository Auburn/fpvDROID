// Native coordinator for the optical loopback diagnostic: decoder line records -> ROI observer -> session.
// Original implementation for SDR FPV; no upstream code reused. Fixed storage, no allocation after construction.
// Not a measurement by itself: it reports only what the observer/correlators validate, and nothing when
// there is no trustworthy input (no presented timestamps, ambiguous or too-few observations).
#pragma once
#include <cstdint>

#include "optical_roi_observer.h"
#include "../render/optical_session.h"

namespace kp {

struct OpticalMeasurementStats {
  uint64_t lines_in = 0;
  uint64_t first_observations = 0, full_observations = 0;
  uint64_t rejected_observations = 0;
  uint64_t transitions_recorded = 0, transitions_rejected = 0;
  uint64_t invalidated_runs = 0;
};

class OpticalMeasurement {
 public:
  struct Config {
    OpticalRoiObserver::Config roi;
    uint32_t seed = 0x6d2b79f5u;
  };
  explicit OpticalMeasurement(Config config);
  bool valid() const { return _roi.valid_config() && _session.valid(); }

  // Timestamp must be in the decoder's steady_clock domain. The caller owns its provenance.
  bool record_presented(double presented_s, bool white);
  // Decoder order. A completed field is consumed when the next field begins.
  void push_line(const OpticalLineSample &line);
  // Flushes the final buffered field, evaluates the run, then starts a fresh run.
  bool finish_run();
  void abort_run();
  void clear();
  OpticalSessionSummary summary() const;
  const OpticalMeasurementStats &stats() const { return _stats; }

 private:
  OpticalRoiObserver _roi;
  OpticalLatencySession _session;
  OpticalMeasurementStats _stats{};
  uint32_t _seed;
  const uint32_t _initial_seed;
  OpticalCorrelationResult _last_first{}, _last_full{};
  uint64_t _seen_generation_resets = 0;
  void next_run();
  void consume_observation(const OpticalRoiObservation &observation);
};

}  // namespace kp
