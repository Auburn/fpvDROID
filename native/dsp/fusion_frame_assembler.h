// FUS-008: assemble selected completed field rows into the existing FrameSink contract.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "deinterlace.h"
#include "fusion_line_runtime.h"
#include "video.h"

namespace kp::fusion {

// Converts selected/fused decoder rows into the FrameSink contract emitted by FrontEnd.
// Match its kStripRows batching and PictureOpts::smooth_lines behaviour. A/B decoder
// generations and field_sequence counters are source-local, not output-field identity.
class FusionFieldAssembler {
 public:
  // Allocate both the field and output buffers, and warm the deinterlacer's scratch storage
  // before the completed-row callback starts. No allocation is needed in push().
  void prepare(int max_width = kFusionLineMaxWidth) {
    _max_width = std::clamp(max_width, 1, kFusionLineMaxWidth);
    _field_pixels.resize(static_cast<std::size_t>(_max_width) * 288u);
    _pixels.resize(static_cast<std::size_t>(_max_width) * 576u);
    _deinterlacer.smooth(reinterpret_cast<const uint8_t *>(_field_pixels.data()), true,
                         _max_width, 288, reinterpret_cast<uint8_t *>(_pixels.data()), 0, 2);
  }

  bool push(const FusionRuntimeResult &result, const uint32_t *pixels,
            const FrameSink &sink, bool strips = true, bool smooth_lines = false) noexcept {
    if (result.output == FusionRuntimeOutput::None || !pixels || !sink ||
        result.width <= 0 || result.width > _max_width ||
        result.field_parity < 0 || result.field_parity > 1 ||
        result.picture_row < 0 || !std::isfinite(result.source_time_seconds)) return false;

    const int height = result.pal ? 576 : 484;
    const int field_rows = height / 2;
    if (result.picture_row >= field_rows) return false;

    // Output-field identity uses shared stream generation and decoded field coordinates.
    // Decoder-local field_sequence/decoder_generation may change on an A/B fallback switch.
    // A repeated row zero with unchanged parity is a duplicate, not a new field: interlaced
    // output fields alternate parity, and accepting it would silently discard a partial field.
    const bool new_field = !_active || result.pal != _pal ||
        result.field_parity != _field_parity ||
        result.input_generation != _input_generation ||
        result.width != _width;

    if (new_field) {
      // A new field may begin only at row zero. This also prevents a source switch or
      // generation change halfway through a field from mixing old and new rows.
      if (result.picture_row != 0) {
        _active = false;
        _next_row = 0;
        _part_y = 0;
        return false;
      }
      _width = result.width;
      _height = height;
      _pal = result.pal;
      _field_parity = result.field_parity;
      _input_generation = result.input_generation;
      _next_row = 0;
      _part_y = 0;
      _last_source_time = 0;
      _timing_valid = true;
      _strips = strips;
      _smooth_lines = smooth_lines;
      _active = true;
    }

    if (result.picture_row != _next_row) {
      // A missing or duplicate row invalidates this field. Do not patch over it with a
      // later row; wait for a clean row-zero boundary.
      _active = false;
      _next_row = 0;
      _part_y = 0;
      return false;
    }

    // A/B fallback can switch between independent callback streams. Their host-arrival
    // timestamps are individually monotonic but are not guaranteed to be monotonic when
    // interleaved. Preserve valid video rows; once timing reverses, mark this whole field's
    // LineTimes unknown so downstream latency diagnostics fail closed instead of dropping
    // otherwise displayable video.
    if (_next_row > 0 && result.source_time_seconds < _last_source_time)
      _timing_valid = false;

    const std::size_t row = static_cast<std::size_t>(result.picture_row);
    std::copy_n(pixels, _width, _field_pixels.begin() + row * static_cast<std::size_t>(_width));
    _row_times[row] = result.source_time_seconds;
    _last_source_time = result.source_time_seconds;
    ++_next_row;

    const bool final_row = _next_row == field_rows;
    // The upper (even-line) smooth field cannot publish its newest interpolated line until
    // the following field row is available. This is the same y1 rule as FrontEnd::row_drawn.
    const int y1 = final_row ? _height :
        (_smooth_lines && _field_parity == 1 ? 2 * _next_row - 1 : 2 * _next_row);

    if (_strips && (y1 - _part_y >= 2 * kStripRows || final_row)) {
      render_lines(_part_y, y1, field_rows);
      Frame frame{reinterpret_cast<const uint8_t *>(_pixels.data()), _width, _height, _part_y, y1,
                  line_times(_part_y, y1, field_rows)};
      sink(frame);
      _part_y = y1;
    }

    if (final_row) {
      if (!_strips) {
        render_lines(0, _height, field_rows);
        Frame frame{reinterpret_cast<const uint8_t *>(_pixels.data()), _width, _height, 0, _height,
                    line_times(0, _height, field_rows)};
        sink(frame);
      }
      _active = false;
    }
    return true;
  }

  void reset() noexcept {
    _active = false;
    _next_row = 0;
    _part_y = 0;
    _last_source_time = 0;
    _timing_valid = true;
  }
  int next_row() const noexcept { return _next_row; }

 private:
  void render_lines(int y0, int y1, int field_rows) noexcept {
    const auto *field = reinterpret_cast<const uint8_t *>(_field_pixels.data());
    auto *frame = reinterpret_cast<uint8_t *>(_pixels.data());
    if (_smooth_lines)
      _deinterlacer.smooth(field, _field_parity == 1, _width, field_rows, frame, y0, y1);
    else
      double_lines(field, _width, field_rows, frame, y0, y1);
  }

  LineTimes line_times(int y0, int y1, int field_rows) const noexcept {
    if (!_timing_valid) return {};
    const int first = std::clamp(y0 / 2, 0, field_rows - 1);
    const int last = std::clamp((y1 - 1) / 2, 0, field_rows - 1);
    return LineTimes{_row_times[static_cast<std::size_t>(first)],
                     _row_times[static_cast<std::size_t>(last)]};
  }

  std::vector<uint32_t> _field_pixels;  // PAL field rows, allocated in prepare()
  std::vector<uint32_t> _pixels;        // complete line-doubled output frame
  Deinterlacer _deinterlacer;            // scratch capacity is warmed in prepare()
  std::array<double, 288> _row_times{};
  int _max_width = 0, _width = 0, _height = 0, _next_row = 0, _part_y = 0, _field_parity = -1;
  bool _pal = false, _active = false, _strips = true, _smooth_lines = false;
  bool _timing_valid = true;
  double _last_source_time = 0;
  uint64_t _input_generation = 0;
};

}  // namespace kp::fusion
