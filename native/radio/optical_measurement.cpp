#include "optical_measurement.h"

#include <algorithm>
#include <cmath>

namespace kp {
namespace {
constexpr uint8_t kRequired = 2 | 4 | 16 | 32 | 64;  // identity, sync lock, samples, both timestamps
constexpr uint8_t kHoldover = 8;
constexpr double kMinDelay = 0.020, kMaxDelay = 1.000, kStep = 0.004, kExclude = 0.060;
constexpr double kDrift = 1.0;       // half-width of the moving mean that removes exposure drift
constexpr double kMinScore = 0.5, kMinMargin = 0.05;  // match quality, not brightness
constexpr int kMinTransitions = 16, kTop = 8;

double median(std::vector<double> &v) {
  std::nth_element(v.begin(), v.begin() + static_cast<long>(v.size() / 2), v.end());
  return v[v.size() / 2];
}

// Subtract a centred moving mean (in time) from x.
void detrend(const std::vector<double> &t, std::vector<double> &x, std::vector<double> &sum) {
  const size_t n = x.size();
  sum.assign(n + 1, 0);
  for (size_t i = 0; i < n; ++i) sum[i + 1] = sum[i] + x[i];
  for (size_t i = 0, lo = 0, hi = 0; i < n; ++i) {
    while (t[lo] < t[i] - kDrift) ++lo;
    while (hi < n && t[hi] <= t[i] + kDrift) ++hi;
    x[i] -= (sum[hi] - sum[lo]) / static_cast<double>(hi - lo);
  }
}
}  // namespace

OpticalMeasurement::OpticalMeasurement()
    : _luma(static_cast<size_t>(kMaxFields) * kRows * kBins),
      _start(static_cast<size_t>(kMaxFields) * kRows), _end(_start.size()) {
  _fields.reserve(kMaxFields);
  _transitions.reserve(kMaxTransitions);
}

void OpticalMeasurement::next_run() {
  _fields.clear();
  _transitions.clear();
  std::fill(_start.begin(), _start.end(), 0.0);
  _source_set = false;
  _poisoned = false;
}

bool OpticalMeasurement::record_presented(double presented_s, bool white, bool present_fence) {
  if (_transitions.empty()) _fence = present_fence;
  if (present_fence != _fence) _poisoned = true;  // never mix timestamp sources
  if (_poisoned || !std::isfinite(presented_s) || presented_s <= 0 ||
      _transitions.size() == kMaxTransitions ||
      (!_transitions.empty() &&
       (presented_s <= _transitions.back().t || white == _transitions.back().white))) {
    ++_stats.transitions_rejected;
    return false;
  }
  _transitions.push_back({presented_s, white});
  ++_stats.transitions_recorded;
  return true;
}

void OpticalMeasurement::push_line(const OpticalLineSample &line) {
  ++_stats.lines_in;
  if ((line.flags & kRequired) != kRequired || (line.flags & kHoldover) || line.picture_row < 0 ||
      line.picture_row >= kRows || !(line.source_line_time_s > 0) ||
      !(line.row_completion_time_s >= line.source_line_time_s)) {
    ++_stats.rejected_observations;
    return;
  }
  if (_source_set && (line.input_stream_generation != _stream ||
                      line.decoder_instance_generation != _decoder)) {
    if (!_poisoned) ++_stats.invalidated_runs;
    _poisoned = true;
    return;
  }
  _source_set = true;
  _stream = line.input_stream_generation;
  _decoder = line.decoder_instance_generation;
  if (_fields.empty() || _fields.back().sequence != line.field_sequence) {
    if (_fields.size() == kMaxFields) { ++_stats.rejected_observations; return; }
    _fields.push_back({line.field_sequence, line.field_parity});
  }
  const size_t c = cell(static_cast<int>(_fields.size()) - 1, line.picture_row);
  _start[c] = line.source_line_time_s;
  _end[c] = line.row_completion_time_s;
  std::copy(line.luma.begin(), line.luma.end(), _luma.begin() + static_cast<long>(c * kBins));
}

void OpticalMeasurement::analyze(OpticalCorrelationResult &first, OpticalCorrelationResult &full) {
  const int fields = static_cast<int>(_fields.size());
  if (static_cast<int>(_transitions.size()) <= kMinTransitions || fields < 64) return;

  // 1. Block means (kBlockRows rows x 1 bin) per field, on the samples the pattern covers for every delay.
  constexpr int kBlocks = kRows / kBlockRows, kCells = kBlocks * kBins;
  struct Series { std::vector<double> t, x; double power = 0; int block = 0, bin = 0; };
  std::vector<Series> series;
  std::vector<double> sum;
  const double from = _transitions.front().t + kMaxDelay, to = _transitions.back().t + kMinDelay;
  for (int c = 0; c < kCells; ++c) {
    Series s;
    s.block = c / kBins;
    s.bin = c % kBins;
    for (int f = 0; f < fields; ++f) {
      double v = 0, t = 0;
      int n = 0;
      for (int r = s.block * kBlockRows; r < (s.block + 1) * kBlockRows; ++r) {
        const size_t k = cell(f, r);
        if (_start[k] <= 0) continue;
        v += _luma[k * kBins + static_cast<size_t>(s.bin)];
        t += _start[k];
        ++n;
      }
      if (n < kBlockRows / 2 || t / n < from || t / n > to) continue;
      if (!s.t.empty() && t / n <= s.t.back()) continue;
      s.t.push_back(t / n);
      s.x.push_back(v / n);
    }
    if (s.t.size() < 64) continue;
    detrend(s.t, s.x, sum);
    for (double v : s.x) s.power += v * v;
    if (s.power > 1e-9) series.push_back(std::move(s));
  }
  if (series.empty()) return;

  // 2. Correlate every block with the pattern at every delay. Brightness offset and scale cancel out.
  const int delays = static_cast<int>((kMaxDelay - kMinDelay) / kStep) + 1;
  std::vector<double> score(static_cast<size_t>(delays), 0), corr(series.size()), best_corr, p;
  int best = 0;
  for (int d = 0; d < delays; ++d) {
    const double delay = kMinDelay + d * kStep;
    for (size_t i = 0; i < series.size(); ++i) {
      const Series &s = series[i];
      p.resize(s.t.size());
      for (size_t k = 0, e = 0; k < s.t.size(); ++k) {
        while (e + 1 < _transitions.size() && _transitions[e + 1].t <= s.t[k] - delay) ++e;
        p[k] = _transitions[e].white ? 1.0 : -1.0;
      }
      detrend(s.t, p, sum);
      double xp = 0, pp = 0;
      for (size_t k = 0; k < p.size(); ++k) { xp += s.x[k] * p[k]; pp += p[k] * p[k]; }
      corr[i] = pp > 1e-9 ? xp / std::sqrt(pp * s.power) : 0;
    }
    std::vector<double> top = corr;
    const size_t n = std::min<size_t>(kTop, top.size());
    std::partial_sort(top.begin(), top.begin() + static_cast<long>(n), top.end(), std::greater<>());
    for (size_t i = 0; i < n; ++i) score[static_cast<size_t>(d)] += top[i] / static_cast<double>(n);
    if (d == 0 || score[static_cast<size_t>(d)] > score[static_cast<size_t>(best)]) {
      best = d;
      best_corr = corr;
    }
  }
  double second = 0;
  for (int d = 0; d < delays; ++d)
    if (std::abs(d - best) * kStep > kExclude) second = std::max(second, score[static_cast<size_t>(d)]);
  const double peak = score[static_cast<size_t>(best)], margin = peak - second;
  first.agreement = full.agreement = peak;
  first.peak_margin = full.peak_margin = margin;
  first.ambiguous = full.ambiguous = peak >= kMinScore && margin < kMinMargin;
  if (peak < kMinScore || margin < kMinMargin) return;
  const double delay = kMinDelay + best * kStep;

  // 3. Keep the blocks that follow the pattern; average their bins into one signal per row.
  const double limit = std::max(0.4, 0.6 * *std::max_element(best_corr.begin(), best_corr.end()));
  std::vector<std::vector<int>> bins(kBlocks);
  for (size_t i = 0; i < series.size(); ++i)
    if (best_corr[i] >= limit) bins[static_cast<size_t>(series[i].block)].push_back(series[i].bin);
  std::vector<float> value(static_cast<size_t>(fields) * kRows, 0.f);
  std::vector<int> rows;
  for (int r = 0; r < kRows; ++r) {
    const auto &use = bins[static_cast<size_t>(r / kBlockRows)];
    if (use.empty()) continue;
    int present = 0;
    for (int f = 0; f < fields; ++f) {
      const size_t k = cell(f, r);
      if (_start[k] <= 0) continue;
      for (int b : use) value[k] += _luma[k * kBins + static_cast<size_t>(b)];
      value[k] /= static_cast<float>(use.size());
      ++present;
    }
    if (present > fields / 2) rows.push_back(r);
  }
  if (rows.size() < 8) return;

  // 4. Time each transition: a row has changed when it passes halfway between its levels before and after.
  std::vector<double> firsts, fulls;
  for (size_t i = 1; i < _transitions.size(); ++i) {
    const double T = _transitions[i].t, at = T + delay, sign = _transitions[i].white ? 1 : -1;
    int lo = 0;
    while (lo < fields - 1 && _start[cell(lo, rows.back())] < at - 0.15) ++lo;
    std::vector<double> onsets;
    std::vector<int> changed;  // field in which each row first shows the new level
    int usable = 0;
    for (int r : rows) {
      double before = 0, after = 0;
      int nb = 0, na = 0;
      for (int f = lo; f < fields; ++f) {
        const size_t k = cell(f, r);
        if (_start[k] <= 0) continue;
        const double dt = _start[k] - at;
        if (dt > 0.10) break;
        if (dt >= -0.10 && dt < -0.025) { before += value[k]; ++nb; }
        if (dt > 0.025) { after += value[k]; ++na; }
      }
      if (!nb || !na) continue;
      before /= nb;
      after /= na;
      if ((after - before) * sign < 2.0) continue;  // below the 8-bit noise floor: says nothing
      ++usable;
      for (int f = lo; f < fields; ++f) {
        const size_t k = cell(f, r);
        if (_start[k] <= 0 || _start[k] < at - 0.025) continue;
        if (_start[k] > at + 0.10) break;
        if ((value[k] - (before + after) / 2) * sign > 0) {
          onsets.push_back(_start[k]);
          changed.push_back(f);
          break;
        }
      }
    }
    const size_t need = (rows.size() * 9 + 9) / 10;
    if (usable < static_cast<int>(rows.size() / 2) || onsets.size() < 2) continue;
    std::sort(onsets.begin(), onsets.end());
    firsts.push_back((onsets[1] - T) * 1000);  // second earliest: one noisy row cannot set it
    if (changed.size() < need) continue;
    std::sort(changed.begin(), changed.end());
    const int f = changed[need - 1];
    // A full frame also needs the adjacent field of the other parity.
    if (f + 1 >= fields || _fields[static_cast<size_t>(f + 1)].sequence != _fields[static_cast<size_t>(f)].sequence + 1 ||
        _fields[static_cast<size_t>(f + 1)].parity == _fields[static_cast<size_t>(f)].parity)
      continue;
    double done = 0;
    for (int r : rows) done = std::max(done, _start[cell(f + 1, r)] > 0 ? _end[cell(f + 1, r)] : 0.0);
    if (done > T) fulls.push_back((done - T) * 1000);
  }
  const auto finish = [](std::vector<double> &v, OpticalCorrelationResult &out) {
    out.samples = v.size();
    if (v.size() < kMinTransitions) return;
    out.delay_ms = median(v);
    out.valid = true;
  };
  finish(firsts, first);
  finish(fulls, full);
}

bool OpticalMeasurement::finish_run() {
  OpticalCorrelationResult first, full;
  if (!_poisoned) analyze(first, full);
  _last_first = first;
  _last_full = full;
  _stats.first_observations += first.samples;
  _stats.full_observations += full.samples;
  bool accepted = false;
  if (first.valid && _first_samples.add(first.delay_ms)) accepted = true;
  if (full.valid && _full_samples.add(full.delay_ms)) accepted = true;
  if (accepted) ++_completed_runs;
  next_run();
  return accepted;
}

void OpticalMeasurement::abort_run() { next_run(); }

void OpticalMeasurement::clear() {
  next_run();
  _first_samples.clear();
  _full_samples.clear();
  _last_first = {};
  _last_full = {};
  _stats = {};
  _completed_runs = 0;
}

OpticalSessionSummary OpticalMeasurement::summary() const {
  OpticalSessionSummary out;
  out.first_pixel = {_last_first, _first_samples.summary()};
  out.full_frame = {_last_full, _full_samples.summary()};
  out.completed_runs = _completed_runs;
  return out;
}

}  // namespace kp
