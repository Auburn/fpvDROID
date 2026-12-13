#include "optical_session.h"
#include <cmath>
#include <cstdint>
#include <iostream>
namespace {
bool check(bool ok, const char *what) {
  if (!ok) std::cerr << "FAIL: " << what << '\n';
  return ok;
}
double transition_time(int index, uint32_t seed) {
  double t = 10.0 + static_cast<double>(seed) * 0.0001;
  for (int j = 0; j <= index; ++j)
    t += 0.145 + static_cast<double>((j * 37 + seed) % 83) / 1000.0;
  return t;
}
bool run_synthetic(kp::OpticalLatencySession &session, double first_delay_s,
                   double full_delay_s, uint32_t seed) {
  session.begin_next_run(seed);
  bool state = false;
  for (int i = 0; i < 56; ++i) {
    state = !state;
    if (!session.record_presented_transition(transition_time(i, seed), state)) return false;
  }
  const double start = transition_time(0, seed) + 1.0;
  const double end = transition_time(55, seed) + 0.02;
  for (double observed = start; observed <= end; observed += 0.02) {
    const auto state_at = [&](double source_time) {
      bool value = false;
      for (int i = 0; i < 56; ++i)
        if (transition_time(i, seed) <= source_time) value = ((i & 1) == 0);
      return value;
    };
    if (!session.observe_first_pixel(observed, state_at(observed - first_delay_s)) ||
        !session.observe_full_frame(observed, state_at(observed - full_delay_s))) return false;
  }
  return session.finish_run();
}
bool independent_metrics_and_summaries() {
  kp::OpticalLatencySession session;
  if (!check(session.valid(), "default session config is valid")) return false;
  if (!check(run_synthetic(session, 0.120, 0.160, 0x12345u), "synthetic run accepted")) return false;
  const auto result = session.summary();
  if (!check(result.first_pixel.samples.valid && result.full_frame.samples.valid,
             "both metrics produce independent summaries")) return false;
  if (!check(result.first_pixel.samples.count == 1 && result.full_frame.samples.count == 1,
             "each metric counts its own accepted run")) return false;
  if (!check(result.first_pixel.latest.valid && result.full_frame.latest.valid,
             "last-run correlation quality survives the automatic next-run reset")) return false;
  if (!check(std::abs(result.first_pixel.samples.median_ms - 120.0) <= 2.0,
             "first-pixel delay matches injected delay")) return false;
  if (!check(std::abs(result.full_frame.samples.median_ms - 160.0) <= 2.0,
             "full-frame delay matches injected delay")) return false;
  if (!check(result.full_frame.samples.median_ms > result.first_pixel.samples.median_ms,
             "full-frame remains distinct from first-pixel arrival")) return false;
  if (!check(run_synthetic(session, 0.140, 0.180, 0x23456u), "second synthetic run accepted")) return false;
  const auto repeated = session.summary();
  if (!check(repeated.completed_runs == 2 && repeated.first_pixel.samples.count == 2 &&
                 repeated.full_frame.samples.count == 2,
             "repeated runs accumulate bounded independent samples")) return false;
  if (!check(repeated.first_pixel.latest.valid && repeated.full_frame.latest.valid,
             "latest correlation quality is retained for the most recent run")) return false;
  return check(!session.finish_run() && repeated.completed_runs == 2,
               "a run cannot be committed twice");
}
bool constant_feedback_fails_closed() {
  kp::OpticalLatencySession session;
  for (int i = 0; i < 48; ++i) {
    const double t = 20.0 + i * 0.17;
    if (!session.record_presented_transition(t, (i & 1) != 0)) return false;
    for (int j = 0; j < 9; ++j) {
      const double observed = t + 0.02 + j * 0.01;
      if (!session.observe_first_pixel(observed, false) ||
          !session.observe_full_frame(observed, false)) return false;
    }
  }
  if (!check(!session.finish_run(), "constant/no-target feedback is not accepted")) return false;
  const auto result = session.summary();
  return check(!result.first_pixel.samples.valid && !result.full_frame.samples.valid &&
               result.completed_runs == 0, "invalid run adds no plausible sample");
}
bool sequence_and_capacity_boundaries() {
  kp::OpticalLatencySession session;
  if (!check(session.valid(), "session starts valid")) return false;
  const auto step = session.next_step();
  if (!check(step.hold_ms >= 125 && step.hold_ms <= 197, "session exposes rate-limited PRBS steps")) return false;
  if (!check(!session.record_presented_transition(0.0, true), "zero presentation timestamp rejected")) return false;
  session.begin_next_run(0);
  return check(!session.valid() && !session.finish_run(), "invalid sequence seed disables the session");
}
}
int main() {
  if (!independent_metrics_and_summaries() || !constant_feedback_fails_closed() ||
      !sequence_and_capacity_boundaries()) return 1;
  std::cout << "Optical session tests passed\n";
  return 0;
}
