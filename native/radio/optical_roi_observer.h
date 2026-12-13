// ROI classification of dense optical line telemetry into first-pixel / full-ROI observations.
// Original implementation for SDR FPV; no upstream code reused. No allocation after construction.
#pragma once
#include <bitset>
#include <cstdint>

#include "optical_line_capture.h"

namespace kp {

// One finished field's evidence, ready for OpticalLatencySession::observe_*().
struct OpticalRoiObservation {
  bool first_valid = false;  // earliest evidence of the current state (line-quantized, source_line_time_s)
  bool first_white = false;
  double first_time_s = 0;
  bool full_valid = false;   // every required ROI row agreed; time = latest row completion in the field
  bool full_white = false;
  double full_time_s = 0;
  // Provenance identifies the completed field (which may be older than the line that triggered completion).
  uint64_t stream_generation = 0, decoder_generation = 0, field_sequence = 0;
  int8_t field_parity = -1;
};

class OpticalRoiObserver {
 public:
  static constexpr int kMaxRow = 1024;
  struct Config {
    int row_begin = 0, row_end = 0;   // picture rows [begin, end)
    int bin_begin = 0, bin_end = 0;   // luma bins  [begin, end)
    int min_rows = 0;                 // distinct ROI rows needed per field; 0 = all rows in the span
    uint8_t black_max = 80, white_min = 176;  // hysteresis band: between them a row is undecided
    uint8_t flags_required = 2 | 4 | 16 | 32 | 64;  // identity, sync lock, samples, both timestamps
  };
  explicit OpticalRoiObserver(Config config);
  bool valid_config() const { return _valid; }
  // Feed lines in decoder order. Returns true when `out` holds a finished field's observation. A field
  // is finished when a line of a different stream/decoder generation or field sequence arrives. A field
  // with missing/undecided/inconsistent rows yields first/full flags false; nothing is interpolated.
  bool push(const OpticalLineSample &line, OpticalRoiObservation &out);
  // Finalize the last buffered field when capture stops; push() otherwise waits for the next field.
  bool flush(OpticalRoiObservation &out);
  void reset();
  uint64_t rejected_lines() const { return _rejected; }
  uint64_t generation_resets() const { return _generation_resets; }

 private:
  Config _cfg;
  bool _valid = false;
  bool _have_field = false;
  uint64_t _stream = 0, _decoder = 0, _field = 0;
  int8_t _field_parity = -1;
  bool _field_parity_valid = false;
  std::bitset<kMaxRow> _seen;
  int _rows_seen = 0, _white_rows = 0, _black_rows = 0;
  bool _has_prev = false, _prev_white = false;  // established state from the last fully consistent field
  bool _first_set = false, _first_white = false;
  double _first_time = 0, _full_time = 0;
  bool _field_first_row_set = false;
  double _field_first_time = 0;
  uint64_t _rejected = 0, _generation_resets = 0;
  void begin_field(const OpticalLineSample &line);
  bool finish_field(OpticalRoiObservation &out);
  void clear_field();
};

}  // namespace kp
