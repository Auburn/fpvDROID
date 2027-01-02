// fpvDROID screen: picture delay. See latency.h.
#include "latency.h"

#include <algorithm>
#include <cstdio>

namespace kp {

namespace {
float ms_between(double from, double to) { return static_cast<float>((to - from) * 1e3); }

// The value a fraction q of the way up v (0.5: the median); 0 for none. Reorders v.
float quantile(std::vector<float> &v, double q) {
  if (v.empty()) return 0;
  const size_t k = std::min(v.size() - 1, static_cast<size_t>(q * static_cast<double>(v.size())));
  std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(k), v.end());
  return v[k];
}

// ... the median, and the samples gone
float take_median(std::vector<float> &v) {
  const float m = quantile(v, 0.5);
  v.clear();
  return m;
}
}  // namespace

void NewLines::add(const NewLines &later) {
  if (later.top_t > 0) top_t = later.top_t;
  if (later.bottom_t > 0) bottom_t = later.bottom_t;
  // (not for ever: a display that is off shows none of them)
  if (parts.size() < 4096) parts.insert(parts.end(), later.parts.begin(), later.parts.end());
}

void LatencyMeter::Samples::add(const NewLines &lines, double to) {
  if (lines.top_t > 0) top.push_back(ms_between(lines.top_t, to));
  if (lines.bottom_t > 0) bottom.push_back(ms_between(lines.bottom_t, to));
  for (const NewLines::Part &p : lines.parts)
    if (p.first_t > 0) parts.push_back(ms_between(p.first_t, to));
}

Delay LatencyMeter::Samples::take() {
  const float slow = quantile(parts, 0.95);
  parts.clear();
  return Delay{take_median(top), take_median(bottom), slow};
}

void LatencyMeter::presented(const Present &p, const NewLines &lines) {
  if (p.swap_ms > 0) _swap.push_back(p.swap_ms);
  if (_t0 <= 0) _t0 = p.t;
  _presents++;
  _handed.add(lines, p.t);
  if (p.expected > 0) _expected.add(lines, p.expected);
  for (const NewLines::Part &part : lines.parts)
    if (part.first_t > 0) _to_screen.push_back(part.to_screen_ms);
  if (p.posted > 0) _render.push_back(ms_between(p.posted, p.t));
  if (p.id) _wait.push_back(Waiting{p.id, p.t, lines});
  // nobody polls (the display gives no times): keep it from growing
  while (_wait.size() > 4096) _wait.pop_front();
}

void LatencyMeter::poll(double now, const std::function<int64_t(uint64_t)> &query) {
  while (!_wait.empty()) {
    const Waiting &p = _wait.front();
    const int64_t v = query(p.id);
    if (v == kPending && now - p.t < kGiveUpS) break;
    if (v == kDropped) {
      _carry.add(p.lines);  // they go up with a later present
      _dropped++;
    } else if (v >= 0) {
      _carry.add(p.lines);
      _displayed.add(_carry, static_cast<double>(v) * 1e-9);
      _carry = {};
      _shown++;
    } else {
      _unknown++;  // given up, or the display cannot say: its lines' times go with it
    }
    _wait.pop_front();
  }
}

LatencyStats LatencyMeter::take(double now, float refresh_hz, bool front) {
  LatencyStats s;
  s.seconds = _t0 > 0 ? static_cast<float>(now - _t0) : 0.f;
  s.presents = _presents;
  s.shown = _shown;
  s.dropped = _dropped;
  s.unknown = _unknown;
  _tail.insert(_tail.end(), _handed.parts.begin(), _handed.parts.end());
  _bench.add({_handed.top, _handed.bottom, _handed.parts, _render, _swap, s.seconds, _presents, _shown, _dropped,
              _unknown});
  s.handed = _handed.take();
  s.displayed = _displayed.take();
  s.expected = _expected.take();
  s.to_screen = take_median(_to_screen);
  s.render = take_median(_render);
  s.swap = take_median(_swap);
  s.refresh_hz = refresh_hz;
  s.front = front;
  _presents = _shown = _dropped = _unknown = 0;
  _t0 = now;
  return s;
}

LatencyTail LatencyMeter::take_tail() {
  LatencyTail t{static_cast<int>(_tail.size()), quantile(_tail, 0.5), quantile(_tail, 0.95), quantile(_tail, 0.99),
                quantile(_tail, 1)};
  _tail.clear();
  return t;
}

LatencyBench LatencyMeter::take_bench() {
  LatencyBench b;
  std::swap(b, _bench);
  return b;
}

void LatencyBench::add(const LatencyBench &later) {
  const auto append = [](std::vector<float> &to, const std::vector<float> &from) {
    const size_t room = kMost - std::min(kMost, to.size());
    to.insert(to.end(), from.begin(), from.begin() + static_cast<std::ptrdiff_t>(std::min(from.size(), room)));
  };
  append(top, later.top);
  append(bottom, later.bottom);
  append(parts, later.parts);
  append(render, later.render);
  append(swap, later.swap);
  seconds += later.seconds;
  presents += later.presents;
  shown += later.shown;
  dropped += later.dropped;
  unknown += later.unknown;
}

void LatencyMeter::forget() {
  _wait.clear();
  _carry = {};
}

std::string latency_json(const LatencyStats &s) {
  const float per_s = s.seconds > 0 ? 1 / s.seconds : 0.f;
  char b[400];
  std::snprintf(b, sizeof b,
                "{\"presents_s\":%.0f,\"shown_s\":%.0f,\"queued_top_ms\":%.1f,\"queued_bottom_ms\":%.1f,"
                "\"queued_slow_ms\":%.1f,\"shown_top_ms\":%.1f,\"shown_bottom_ms\":%.1f,\"shown_slow_ms\":%.1f,"
                "\"expected_top_ms\":%.1f,\"expected_bottom_ms\":%.1f,\"expected_slow_ms\":%.1f,"
                "\"refresh_hz\":%.1f,\"front\":%s}",
                s.presents * per_s, s.shown * per_s, s.handed.top, s.handed.bottom, s.handed.slow, s.displayed.top,
                s.displayed.bottom, s.displayed.slow, s.expected.top, s.expected.bottom, s.expected.slow, s.refresh_hz,
                s.front ? "true" : "false");
  return b;
}

std::string latency_log(const LatencyStats &s, const LatencyTail &tail) {
  char b[700];
  std::snprintf(b, sizeof b,
                "screen%s: %d presents in %.1f s (%d shown, %d replaced, %d not known), display %.0f Hz; picture taken "
                "-> handed over: top %.1f ms, bottom %.1f ms; -> shown: top %.1f ms, bottom %.1f ms (95%% of the parts %.1f); "
                "-> expected shown: top %.1f ms, bottom %.1f ms; to the screen %.1f ms, render %.1f ms (swap %.1f); all %d "
                "parts since the last such line handed over: %.1f ms (95%% %.1f, 99%% %.1f, worst %.1f)",
                s.front ? " (front buffer: handed over = drawn on screen)" : "", s.presents, s.seconds, s.shown,
                s.dropped, s.unknown, s.refresh_hz, s.handed.top, s.handed.bottom, s.displayed.top, s.displayed.bottom,
                s.displayed.slow, s.expected.top, s.expected.bottom, s.to_screen, s.render, s.swap, tail.parts, tail.median, tail.p95, tail.p99, tail.worst);
  return b;
}

std::string bench_json(LatencyBench &b, float refresh_hz, bool front) {
  char t[900];
  std::snprintf(t, sizeof t,
                "{\"seconds\":%.1f,\"presents\":%d,\"shown\":%d,\"replaced\":%d,\"unknown\":%d,\"pictures\":%zu,"
                "\"top_ms\":%.2f,\"top_p95_ms\":%.2f,\"bottom_ms\":%.2f,\"parts\":%zu,\"part_ms\":%.2f,"
                "\"part_p95_ms\":%.2f,\"part_p99_ms\":%.2f,\"part_worst_ms\":%.2f,\"render_ms\":%.2f,"
                "\"render_p95_ms\":%.2f,\"swap_ms\":%.2f,\"swap_p95_ms\":%.2f,\"refresh_hz\":%.1f,\"front\":%s}",
                b.seconds, b.presents, b.shown, b.dropped, b.unknown, b.top.size(), quantile(b.top, 0.5),
                quantile(b.top, 0.95), quantile(b.bottom, 0.5), b.parts.size(), quantile(b.parts, 0.5),
                quantile(b.parts, 0.95), quantile(b.parts, 0.99), quantile(b.parts, 1), quantile(b.render, 0.5),
                quantile(b.render, 0.95), quantile(b.swap, 0.5), quantile(b.swap, 0.95), refresh_hz,
                front ? "true" : "false");
  return t;
}

}  // namespace kp
