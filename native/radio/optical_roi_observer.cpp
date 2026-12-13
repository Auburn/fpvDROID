#include "optical_roi_observer.h"

#include <algorithm>
#include <cmath>

namespace kp {

OpticalRoiObserver::OpticalRoiObserver(Config config) : _cfg(config) {
  _valid = _cfg.row_begin >= 0 && _cfg.row_end > _cfg.row_begin && _cfg.row_end <= kMaxRow &&
           _cfg.bin_begin >= 0 && _cfg.bin_end > _cfg.bin_begin &&
           _cfg.bin_end <= static_cast<int>(OpticalLineSample::kLumaBins) &&
           _cfg.black_max < _cfg.white_min && _cfg.min_rows >= 0;
  if (_cfg.min_rows == 0) _cfg.min_rows = _cfg.row_end - _cfg.row_begin;
  if (_cfg.min_rows < 0 || _cfg.min_rows > _cfg.row_end - _cfg.row_begin) _valid = false;
}

void OpticalRoiObserver::clear_field() {
  _seen.reset();
  _rows_seen = _white_rows = _black_rows = 0;
  _field_first_row_set = false;
  _field_parity = -1;
  _field_parity_valid = false;
  _field_first_time = 0;
  _full_time = 0;
  _first_set = false;
  _first_white = false;
  _first_time = 0;
}

void OpticalRoiObserver::reset() {
  clear_field();
  _have_field = false;
  _has_prev = false;
}

void OpticalRoiObserver::begin_field(const OpticalLineSample &line) {
  clear_field();
  _have_field = true;
  _stream = line.input_stream_generation;
  _decoder = line.decoder_instance_generation;
  _field = line.field_sequence;
  _field_parity = line.field_parity;
  _field_parity_valid = line.field_parity == 0 || line.field_parity == 1;
}

bool OpticalRoiObserver::finish_field(OpticalRoiObservation &out) {
  out = OpticalRoiObservation{};
  out.stream_generation = _stream;
  out.decoder_generation = _decoder;
  out.field_sequence = _field;
  out.field_parity = static_cast<int8_t>(_field_parity);
  // picture_row restarts within each field. Never combine rows with unknown or mixed parity.
  const bool covered = _field_parity_valid && _rows_seen >= _cfg.min_rows;
  const bool consistent = covered && (_white_rows == 0 || _black_rows == 0) &&
                          (_white_rows + _black_rows) >= _cfg.min_rows;
  if (consistent) {
    const bool white = _white_rows > 0;
    out.full_valid = true;
    out.full_white = white;
    out.full_time_s = _full_time;  // latest row completion in this field, independent of arrival order
    out.first_valid = true;
    out.first_white = white;
    out.first_time_s = _field_first_time;
    _has_prev = true;
    _prev_white = white;
  } else if (covered && _has_prev && (_white_rows + _black_rows) >= _cfg.min_rows) {
    // Transition inside the field: rows before the change are the old state. The earliest row that
    // already shows the new state is the first-pixel evidence; the full-ROI observation is omitted.
    out.first_valid = _first_set;
    out.first_white = _first_white;
    out.first_time_s = _first_time;
  }
  const bool produced = out.first_valid || out.full_valid || covered || _rows_seen > 0;
  clear_field();
  return produced;
}

bool OpticalRoiObserver::flush(OpticalRoiObservation &out) {
  out = OpticalRoiObservation{};
  if (!_valid || !_have_field) return false;
  const bool produced = finish_field(out);
  _have_field = false;
  // flush() ends a capture epoch. Do not let a later capture inherit the old
  // image state, even if its first sample arrives before a new field boundary.
  _has_prev = false;
  return produced;
}

bool OpticalRoiObserver::push(const OpticalLineSample &line, OpticalRoiObservation &out) {
  if (!_valid) return false;
  bool finished = false;
  if (_have_field && (line.input_stream_generation != _stream ||
                      line.decoder_instance_generation != _decoder || line.field_sequence != _field)) {
    const bool new_source = line.input_stream_generation != _stream ||
                            line.decoder_instance_generation != _decoder;
    finished = finish_field(out);  // the old field is judged against the old source's state
    if (new_source) {
      // A new source/decoder invalidates the established state; never carry it across.
      _has_prev = false;
      ++_generation_resets;
    }
    _have_field = false;
  }
  if (!_have_field) begin_field(line);

  // Parity is field identity, not merely a per-row quality flag. Poison the whole field
  // on any unknown or contradictory row, even when that row is otherwise incomplete.
  if (line.field_parity < 0 || line.field_parity > 1 || line.field_parity != _field_parity) {
    _field_parity_valid = false;
    ++_rejected;
    return finished;
  }
  if ((line.flags & _cfg.flags_required) != _cfg.flags_required || (line.flags & 8u) ||
      line.picture_row < _cfg.row_begin || line.picture_row >= _cfg.row_end) {
    if (line.picture_row >= _cfg.row_begin && line.picture_row < _cfg.row_end) ++_rejected;
    return finished;
  }
  // Validity flags are necessary but not sufficient: reject corrupted/non-finite clock values and
  // impossible completion-before-source ordering before they can enter the correlator.
  if (!std::isfinite(line.source_line_time_s) || !std::isfinite(line.row_completion_time_s) ||
      line.row_completion_time_s < line.source_line_time_s) {
    ++_rejected;
    return finished;
  }
  int sum = 0;
  for (int b = _cfg.bin_begin; b < _cfg.bin_end; ++b) sum += line.luma[static_cast<size_t>(b)];
  const int mean = sum / (_cfg.bin_end - _cfg.bin_begin);
  bool white;
  if (mean >= _cfg.white_min) white = true;
  else if (mean <= _cfg.black_max) white = false;
  else { ++_rejected; return finished; }  // undecided: omit, do not guess

  if (_seen.test(static_cast<size_t>(line.picture_row))) { ++_rejected; return finished; }
  _seen.set(static_cast<size_t>(line.picture_row));
  ++_rows_seen;
  (white ? _white_rows : _black_rows)++;
  _full_time = std::max(_full_time, line.row_completion_time_s);
  if (!_field_first_row_set || line.source_line_time_s < _field_first_time) {
    _field_first_row_set = true;
    _field_first_time = line.source_line_time_s;
  }
  // First row (earliest source time) showing a state different from the established one.
  if (_has_prev && white != _prev_white && (!_first_set || line.source_line_time_s < _first_time)) {
    _first_set = true;
    _first_white = white;
    _first_time = line.source_line_time_s;
  }
  return finished;
}

}  // namespace kp
