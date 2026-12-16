// Synthetic only: a PAL-like field raster with a known delay. No claim of physical accuracy.
#include "optical_measurement.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <memory>
#include <random>

namespace {
struct Scene {
  double dark = 16, light = 235, noise = 0, drift = 0;
  bool target = true, restart = false;
};
struct Run { bool accepted; kp::OpticalSessionSummary s; };

Run run(const Scene &sc) {
  auto m = std::make_unique<kp::OpticalMeasurement>();
  std::mt19937 rng(7);
  std::normal_distribution<double> n(0, 1);
  std::vector<double> at;
  double t = 10;
  for (int i = 0; i < 64; ++i) {
    t += 0.145 + static_cast<double>(rng() % 200) / 1000;
    at.push_back(t);
    m->record_presented(t, (i & 1) == 0);
  }
  uint64_t field = 0;
  size_t next = 0;
  for (double f = at.front(); f < at.back() + 1.2; f += 0.02, ++field)
    for (int r = 0; r < 288; ++r) {
      const double now = f + r * 64e-6;
      while (next < at.size() && at[next] + 0.150 <= now) ++next;
      const bool white = next && ((next - 1) & 1) == 0;
      kp::OpticalLineSample s;
      s.input_stream_generation = sc.restart && now > at[32] ? 2 : 1;
      s.field_sequence = field;
      s.picture_row = r;
      s.field_parity = static_cast<int8_t>(field & 1);
      s.flags = 2 | 4 | 16 | 32 | 64;
      s.source_line_time_s = now;
      s.row_completion_time_s = now + 50e-6;
      for (int b = 0; b < 32; ++b) {
        const bool inside = sc.target && r >= 60 && r < 220 && b >= 8 && b < 24;
        const double v = (inside && white ? sc.light : sc.dark) + sc.noise * n(rng) +
                         sc.drift * std::sin(now);
        s.luma[static_cast<size_t>(b)] = static_cast<uint8_t>(std::clamp(v, 0.0, 255.0));
      }
      m->push_line(s);
    }
  const bool ok = m->finish_run();
  return {ok, m->summary()};
}

bool recovers(const char *name, const Scene &sc) {
  const Run r = run(sc);
  const double a = r.s.first_pixel.latest.delay_ms, b = r.s.full_frame.latest.delay_ms;
  const bool ok = r.accepted && r.s.first_pixel.latest.valid && r.s.full_frame.latest.valid &&
                  a > 145 && a < 165 && b > a && b < 205;
  std::cout << (ok ? "ok   " : "FAIL ") << name << ": first " << a << " ms, full " << b << " ms, score "
            << r.s.first_pixel.latest.agreement << '\n';
  return ok;
}
bool rejects(const char *name, const Scene &sc) {
  const bool ok = !run(sc).accepted;
  std::cout << (ok ? "ok   " : "FAIL ") << name << '\n';
  return ok;
}
bool keeps_state_safe() {
  auto m = std::make_unique<kp::OpticalMeasurement>();
  bool ok = !m->finish_run();  // no data, no number
  ok = m->record_presented(1.0, false, false) && !m->record_presented(1.3, true, true) && ok;  // mixed sources
  ok = !m->finish_run() && m->record_presented(2.0, false, true) && ok;  // next run starts clean
  m->abort_run();
  m->clear();
  ok = ok && m->stats().transitions_recorded == 0 && m->summary().completed_runs == 0;
  std::cout << (ok ? "ok   " : "FAIL ") << "mixed sources, empty run, clear\n";
  return ok;
}
}  // namespace

int main() {
  bool ok = recovers("clean", {});
  ok = recovers("raised black, dim white", {120, 150}) && ok;
  ok = recovers("low contrast with noise", {90, 110, 5}) && ok;
  ok = recovers("exposure drift", {60, 150, 2, 25}) && ok;
  ok = rejects("no target", {80, 80, 5, 0, false}) && ok;
  ok = rejects("source restart", {16, 235, 0, 0, true, true}) && ok;
  ok = keeps_state_safe() && ok;
  return ok ? 0 : 1;
}
