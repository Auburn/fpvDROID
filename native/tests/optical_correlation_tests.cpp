#include "optical_correlation.h"
#include "optical_sequence.h"

#include <cmath>
#include <iostream>

namespace {
bool check(bool ok, const char *what) {
  if (!ok) std::cerr << "FAIL: " << what << '\n';
  return ok;
}

bool test_jittered_prbs_delay_with_drops_and_noise() {
  constexpr double delay_s = 0.237;
  kp::OpticalTransitionSequence sequence({0x12345678u, 125, 197, 8});
  kp::OpticalSequenceCorrelator corr({80, 500, 2, 24, 32, 0.80, 0.02});
  if (!check(sequence.valid() && corr.valid_config(), "valid PRBS/correlator configuration")) return false;

  double clock_s = 10.0;
  bool state = false;
  double first_transition = 0, last_transition = 0;
  for (int i = 0; i < 64; ++i) {
    const auto step = sequence.next();
    clock_s += step.hold_ms / 1000.0;
    if (!step.changed) continue;
    state = step.white;
    if (!corr.add_transition(clock_s, state)) return check(false, "record actual transition");
    if (first_transition == 0) first_transition = clock_s;
    last_transition = clock_s;
  }
  if (!check(first_transition > 0 && last_transition > first_transition, "enough PRBS transitions")) return false;

  // The decoder runs at 50 Hz here. Drop every 13th callback and flip a small number
  // of luma classifications to model noise/exposure variation without inventing timestamps.
  int sample = 0;
  for (double t = first_transition + 0.52; t <= last_transition + 0.08; t += 0.020, ++sample) {
    if (sample % 13 == 4) continue;
    const double source_t = t - delay_s;
    bool observed = false;
    bool have = false;
    // The test reconstructs the known PRBS state at source_t from the scheduled events.
    // Replaying the same deterministic scheduler gives the event list used above.
    kp::OpticalTransitionSequence replay({0x12345678u, 125, 197, 8});
    double replay_t = 10.0;
    bool replay_state = false;
    for (int i = 0; i < 64; ++i) {
      const auto step = replay.next();
      replay_t += step.hold_ms / 1000.0;
      if (step.changed) replay_state = step.white;
      if (replay_t <= source_t) { observed = replay_state; have = true; }
      else break;
    }
    if (!have) continue;
    if (sample % 47 == 9) observed = !observed;
    if (!corr.add_observation(t, observed)) return check(false, "record decoded observation");
  }
  const auto result = corr.evaluate();
  return check(result.valid, "correlation accepted only with a distinct high-quality peak") &&
         check(std::abs(result.delay_ms - delay_s * 1000.0) <= 22.0, "delay recovered within raster sampling uncertainty") &&
         check(result.samples >= 32 && result.agreement >= 0.80, "sample count and agreement reported") &&
         check(result.peak_margin >= 0.02, "distinct peak margin reported");
}

bool test_periodic_pattern_is_ambiguous() {
  kp::OpticalSequenceCorrelator corr({100, 500, 2, 20, 32, 0.80, 0.02});
  if (!check(corr.valid_config(), "periodic test config")) return false;
  bool white = false;
  for (int i = 0; i < 80; ++i) {
    white = !white;
    if (!corr.add_transition(10.0 + i * 0.100, white)) return check(false, "periodic transition accepted");
  }
  for (int i = 0; i < 1500; ++i) {
    const double t = 10.5 + i * 0.020;
    const double source = t - 0.200;
    bool observed = false;
    for (int event = 0; event < 80; ++event) {
      if (10.0 + event * 0.100 > source) break;
      observed = (event & 1) == 0;
    }
    if (!corr.add_observation(t, observed)) return check(false, "periodic observation accepted");
  }
  const auto result = corr.evaluate();
  return check(!result.valid && result.ambiguous, "repeating blink pattern is explicitly rejected as ambiguous");
}

bool test_constant_feedback_does_not_make_a_result() {
  kp::OpticalSequenceCorrelator corr({80, 500, 2, 24, 32, 0.82, 0.025});
  bool white = false;
  for (int i = 0; i < 80; ++i) {
    white = !white;
    if (!corr.add_transition(20.0 + i * 0.150, white)) return false;
  }
  for (int i = 0; i < 1500; ++i)
    if (!corr.add_observation(21.0 + i * 0.020, false)) return false;
  const auto result = corr.evaluate();
  return check(!result.valid, "constant/no-target feedback cannot produce a latency");
}

bool test_invalid_order_and_bounded_storage() {
  kp::OpticalSequenceCorrelator too_narrow({100, 120, 2, 24, 16, 0.8, 0.02});
  if (!check(!too_narrow.valid_config(),
             "delay window must contain a non-neighbouring competitor outside peak exclusion")) return false;
  kp::OpticalSequenceCorrelator coarse_grid({100, 200, 60, 70, 16, 0.8, 0.02});
  if (!check(!coarse_grid.valid_config(),
             "candidate grid must leave a non-neighbouring competitor for every best-delay position")) return false;
  kp::OpticalSequenceCorrelator corr;
  if (!check(corr.valid_config(), "default config valid")) return false;
  if (!check(corr.add_transition(1.0, false), "first state accepted")) return false;
  if (!check(!corr.add_transition(1.0, true) && !corr.add_transition(1.1, false),
             "duplicate timestamps and repeated states rejected")) return false;
  if (!check(corr.add_transition(1.2, true), "monotonic state transition accepted")) return false;
  if (!check(corr.add_observation(1.3, true), "first observation accepted")) return false;
  if (!check(!corr.add_observation(1.3, false) && !corr.add_observation(1.2, false),
             "non-monotonic observations rejected")) return false;
  for (size_t i = 1; i < kp::OpticalSequenceCorrelator::kMaxObservations; ++i)
    if (!corr.add_observation(1.3 + i * 0.001, true)) return false;
  return check(!corr.add_observation(2.0, true), "observation capacity is fixed");
}
}  // namespace

int main() {
  if (!test_jittered_prbs_delay_with_drops_and_noise() ||
      !test_periodic_pattern_is_ambiguous() ||
      !test_constant_feedback_does_not_make_a_result() ||
      !test_invalid_order_and_bounded_storage()) return 1;
  std::cout << "Optical correlation tests passed\n";
  return 0;
}
