// Bounded PRBS-to-decoded-video correlation for optical loopback latency.
// First-pixel and full-frame measurements use independent instances with the same
// presented transition history and their own decoded observation streams.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

namespace kp {

struct OpticalCorrelationResult {
  bool valid = false;
  bool ambiguous = false;
  size_t samples = 0;
  double delay_ms = 0;
  double agreement = 0;    // fraction of decoded observations matching the delayed PRBS
  double peak_margin = 0;  // best agreement minus best non-neighbouring delay candidate
};

class OpticalSequenceCorrelator {
 public:
  static constexpr size_t kMaxTransitions = 128;
  static constexpr size_t kMaxObservations = 8192;

  struct Config {
    uint16_t min_delay_ms = 20;
    uint16_t max_delay_ms = 1000;
    uint16_t delay_step_ms = 2;
    uint16_t peak_exclusion_ms = 24;
    uint16_t min_samples = 32;
    double min_agreement = 0.82;
    double min_peak_margin = 0.025;
  };

  OpticalSequenceCorrelator();
  explicit OpticalSequenceCorrelator(Config config);

  bool valid_config() const { return _config_valid; }
  void reset();

  // Record only actual display-presented state changes, never scheduled deadlines
  // or repeated-state dwell steps. Timestamps must be monotonic in steady-clock seconds.
  bool add_transition(double presented_s, bool white);

  // Add a decoded ROI state observation from the same monotonic clock domain.
  // Invalid/missing frames should be omitted by the caller, not guessed or interpolated.
  bool add_observation(double observed_s, bool white);

  // A result is valid only when the best delay has enough observations, high agreement,
  // and a distinct non-local peak margin. A high score alone is not confidence.
  OpticalCorrelationResult evaluate() const;

 private:
  struct Event { double time_s = 0; bool white = false; };
  Config _cfg{};
  std::array<Event, kMaxTransitions> _transitions{};
  std::array<Event, kMaxObservations> _observations{};
  size_t _transition_count = 0;
  size_t _observation_count = 0;
  bool _config_valid = false;

};

}  // namespace kp
