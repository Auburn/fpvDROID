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
  uint64_t rejected_observations = 0;  // observation refused by the correlator (e.g. non-monotonic time)
  uint64_t transitions_recorded = 0, transitions_rejected = 0;
  uint64_t invalidated_runs = 0;       // runs discarded because the source/decoder generation changed
};

class OpticalMeasurement {
 public:
  struct Config {
    OpticalRoiObserver::Config roi;  // supplied by the caller's ROI selection/alignment
    uint32_t seed = 0x6d2b79f5u;
  };
  explicit OpticalMeasurement(Config config);
  bool valid() const { return _roi.valid_config() && _session.valid(); }

  // Target state change timestamp in the decoder's CLOCK_MONOTONIC domain. present_fence distinguishes
  // a SurfaceFlinger present-fence signal from the HWUI frame-commit fallback; mixed-source runs fail closed.
  bool record_presented(double presented_s, bool white, bool present_fence = false);
  // Decoder order. Routes any finished field to the session's first-pixel / full-frame correlators.
  void push_line(const OpticalLineSample &line);
  // Evaluate the run; true if at least one metric was valid. Then start a fresh run.
  bool finish_run();
  // Abandon the run (stop/lifecycle/source loss). Keeps accepted samples of earlier runs.
  void abort_run();
  void clear();  // forget all runs and samples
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
  bool _pending_field_valid = false;
  uint64_t _pending_stream = 0, _pending_decoder = 0, _pending_sequence = 0;
  int8_t _pending_parity = -1;
  bool _pending_white = false;
  double _pending_completion_s = 0;
  bool _presentation_source_set = false, _presentation_source_fence = false;
  bool _presentation_source_mismatch = false;
  void next_run();
  void consume_observation(const OpticalRoiObservation &observation);
};

}  // namespace kp
