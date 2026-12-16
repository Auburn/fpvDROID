// Contrast-only optical loopback analysis: no black/white levels and no separate ROI alignment.
// Decoded rows are stored during a run; finish_run() finds which parts of the picture follow the presented
// pattern (normalized correlation over candidate delays), then times each transition row by row at the
// halfway point between the levels just before and after it. Fixed storage, allocated at construction.
#pragma once
#include <cstdint>
#include <vector>

#include "optical_line_capture.h"
#include "../render/optical_session.h"

namespace kp {

struct OpticalMeasurementStats {
  uint64_t lines_in = 0;
  uint64_t first_observations = 0, full_observations = 0;  // transitions timed
  uint64_t rejected_observations = 0;                      // lines refused (quality, order, capacity)
  uint64_t transitions_recorded = 0, transitions_rejected = 0;
  uint64_t invalidated_runs = 0;  // source/decoder restarted during a run
};

class OpticalMeasurement {
 public:
  static constexpr int kRows = 320, kBins = OpticalLineSample::kLumaBins, kBlockRows = 16;
  static constexpr int kMaxFields = 4096;  // about 80 s of PAL fields
  static constexpr int kMaxTransitions = 128;

  OpticalMeasurement();
  bool record_presented(double presented_s, bool white, bool present_fence = false);
  void push_line(const OpticalLineSample &line);
  bool finish_run();  // true if at least one metric was valid; then starts a fresh run
  void abort_run();
  void clear();
  OpticalSessionSummary summary() const;
  const OpticalMeasurementStats &stats() const { return _stats; }

 private:
  struct Transition { double t; bool white; };
  struct Field { uint64_t sequence; int parity; };
  size_t cell(int f, int r) const { return static_cast<size_t>(f) * kRows + static_cast<size_t>(r); }
  void next_run();
  void analyze(OpticalCorrelationResult &first, OpticalCorrelationResult &full);

  std::vector<uint8_t> _luma;     // field x row x bin
  std::vector<double> _start, _end;  // field x row; 0 = row missing
  std::vector<Field> _fields;
  std::vector<Transition> _transitions;
  OpticalLatencySamples<> _first_samples, _full_samples;
  OpticalCorrelationResult _last_first{}, _last_full{};
  OpticalMeasurementStats _stats{};
  size_t _completed_runs = 0;
  uint64_t _stream = 0, _decoder = 0;
  bool _source_set = false, _fence = false, _poisoned = false;
};

}  // namespace kp
