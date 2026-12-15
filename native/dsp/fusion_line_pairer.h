// FUS-008: bounded SPSC completed-line queues and conservative cross-decoder row pairing.
// Original SDR FPV implementation. Rows are copied into preallocated queue storage; no decoder PLL is modified.
#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>
#include "video.h"

namespace kp {
constexpr int kFusionLineMaxWidth = 720;

struct FusionLineRecord {
  std::array<uint32_t, kFusionLineMaxWidth> pixels{};
  int width = 0;
  bool pal = false;
  int field_parity = -1;
  uint64_t field_sequence = 0;
  int64_t picture_row = -1;
  bool pal_v_switched = false;
  bool samples_valid = false;
  bool hsync_locked = false;
  bool holdover = false;
  bool colour_valid = false;
  uint64_t input_generation = 0;
  uint64_t decoder_generation = 0;
  double source_time_s = 0;
  double completion_time_s = 0;
  double arrival_time_s = 0;  // host steady-clock callback arrival; used only for freshness/fallback
  bool valid = false;
};

// One producer (one decoder callback) and one consumer (fusion worker). Capacity is fixed at construction.
// On overflow the newest row is rejected; the producer never waits for the consumer.
template <size_t Capacity>
class FusionLineQueue {
  static_assert(Capacity >= 2);
 public:
  bool push(const CompletedLine &line, double arrival_time_s = std::numeric_limits<double>::quiet_NaN()) noexcept {
    // Generation is control-plane metadata, not row payload. Observe it before validating the
    // payload so even a malformed first callback after a restart flushes rows from the old
    // decoder epoch. Otherwise an invalid restart row could leave stale rows pairable.
    const std::pair<uint64_t, uint64_t> generation{
        line.input_stream_generation, line.decoder_instance_generation};
    if (!_producer_generation_known) {
      // The first observed generation establishes the queue's initial identity; there are
      // no older rows to invalidate, even when the consumer was constructed before the producer.
      _producer_generation = generation;
      _producer_generation_known = true;
      _producer_has_time = false;
    } else if (generation != _producer_generation) {
      _producer_generation = generation;
      _producer_has_time = false;  // A new stream/decoder may restart its monotonic epoch.
      _generation_epoch.fetch_add(1, std::memory_order_release);
    }

    if (!line.identity_valid || !line.pixels || !line.samples_valid || !line.source_line_time_valid ||
        !line.row_completion_time_valid || line.width <= 0 || line.width > kFusionLineMaxWidth ||
        line.field_parity < 0 || line.field_parity > 1 || line.picture_row < 0 ||
        !std::isfinite(line.source_line_time_estimate) ||
        !std::isfinite(line.row_completion_time_estimate) ||
        line.row_completion_time_estimate < line.source_line_time_estimate) {
      _invalid.fetch_add(1, std::memory_order_relaxed);
      _invalid_payload.fetch_add(1, std::memory_order_relaxed);
      return false;
    }
    // Decoder callbacks are ordered. Reject time regressions within one runtime generation:
    // otherwise the pairer can mistake an old row for the oldest pending row and discard good data.
    if (_producer_has_time && line.source_line_time_estimate < _producer_last_source_time) {
      _invalid.fetch_add(1, std::memory_order_relaxed);
      _source_time_regressions.fetch_add(1, std::memory_order_relaxed);
      return false;
    }
    if (_producer_has_time && line.row_completion_time_estimate < _producer_last_completion_time) {
      _invalid.fetch_add(1, std::memory_order_relaxed);
      _completion_time_regressions.fetch_add(1, std::memory_order_relaxed);
      return false;
    }
    // Track every valid callback, including rows rejected for capacity, so a later callback
    // cannot move backwards behind a row that was observed but dropped.
    _producer_last_source_time = line.source_line_time_estimate;
    _producer_last_completion_time = line.row_completion_time_estimate;
    _producer_has_time = true;
    const size_t head = _head.load(std::memory_order_relaxed);
    const size_t tail = _tail.load(std::memory_order_acquire);
    if (head - tail >= Capacity) {
      _overflow.fetch_add(1, std::memory_order_relaxed);
      if (std::isfinite(arrival_time_s) && arrival_time_s >= 0.0 &&
          arrival_time_s <= static_cast<double>(std::numeric_limits<int64_t>::max()) * 1e-9) {
        // Convert to the nearest nanosecond; truncation can lose 1 ns when a decimal
        // timestamp is represented just below its exact binary value.
        _last_overflow_time_ns.store(static_cast<int64_t>(std::llround(arrival_time_s * 1e9)),
                                     std::memory_order_release);
      }
      return false;
    }
    Slot &slot = _slots[head % Capacity];
    std::copy_n(line.pixels, line.width, slot.record.pixels.begin());
    slot.record.width = line.width;
    slot.record.pal = line.pal;
    slot.record.field_parity = line.field_parity;
    slot.record.field_sequence = line.field_sequence;
    slot.record.picture_row = line.picture_row;
    slot.record.pal_v_switched = line.pal_v_switched;
    slot.record.samples_valid = line.samples_valid;
    slot.record.hsync_locked = line.hsync_locked;
    slot.record.holdover = line.holdover;
    slot.record.colour_valid = line.colour_valid;
    slot.record.input_generation = line.input_stream_generation;
    slot.record.decoder_generation = line.decoder_instance_generation;
    slot.record.source_time_s = line.source_line_time_estimate;
    slot.record.completion_time_s = line.row_completion_time_estimate;
    slot.record.arrival_time_s = arrival_time_s;  // NaN means caller supplied no common host-clock arrival time
    slot.record.valid = true;
    const size_t occupancy = head + 1 - tail;
    size_t high = _high_watermark.load(std::memory_order_relaxed);
    while (occupancy > high &&
           !_high_watermark.compare_exchange_weak(high, occupancy, std::memory_order_relaxed)) {}
    _head.store(head + 1, std::memory_order_release);
    return true;
  }

  const FusionLineRecord *front() const noexcept {
    const size_t tail = _tail.load(std::memory_order_relaxed);
    if (tail == _head.load(std::memory_order_acquire)) return nullptr;
    return &_slots[tail % Capacity].record;
  }
  void pop() noexcept {
    const size_t tail = _tail.load(std::memory_order_relaxed);
    if (tail != _head.load(std::memory_order_acquire))
      _tail.store(tail + 1, std::memory_order_release);
  }
  // Consume a borrowed front row only if its producer generation stayed stable while
  // the consumer staged it. A false result means the caller must discard staged output.
  bool pop_if_generation_epoch(uint64_t expected_epoch) noexcept {
    if (generation_epoch() != expected_epoch) return false;
    pop();
    return generation_epoch() == expected_epoch;
  }
  size_t size() const noexcept {
    const size_t h = _head.load(std::memory_order_acquire);
    const size_t t = _tail.load(std::memory_order_acquire);
    return h - t;
  }
  uint64_t overflow_count() const noexcept { return _overflow.load(std::memory_order_relaxed); }
  size_t high_watermark() const noexcept { return _high_watermark.load(std::memory_order_relaxed); }
  // Host steady-clock callback-arrival time of the most recent capacity overflow (ns; 0 if unavailable).
  int64_t last_overflow_time_ns() const noexcept { return _last_overflow_time_ns.load(std::memory_order_acquire); }
  uint64_t invalid_count() const noexcept { return _invalid.load(std::memory_order_relaxed); }
  uint64_t invalid_payload_count() const noexcept { return _invalid_payload.load(std::memory_order_relaxed); }
  uint64_t source_time_regression_count() const noexcept { return _source_time_regressions.load(std::memory_order_relaxed); }
  uint64_t completion_time_regression_count() const noexcept { return _completion_time_regressions.load(std::memory_order_relaxed); }
  // Changes as soon as the producer observes a new stream/decoder generation, even if its row
  // cannot be enqueued. The consumer uses this out-of-band signal to flush stale queued rows.
  uint64_t generation_epoch() const noexcept { return _generation_epoch.load(std::memory_order_acquire); }
  void clear_consumer() noexcept { _tail.store(_head.load(std::memory_order_acquire), std::memory_order_release); }

 private:
  struct Slot { FusionLineRecord record; };
  std::array<Slot, Capacity> _slots{};
  // Producer-only state: push() is called by exactly one decoder callback thread.
  std::pair<uint64_t, uint64_t> _producer_generation{};
  double _producer_last_source_time = 0, _producer_last_completion_time = 0;
  bool _producer_generation_known = false, _producer_has_time = false;
  alignas(64) std::atomic<size_t> _head{0};
  alignas(64) std::atomic<size_t> _tail{0};
  std::atomic<uint64_t> _overflow{0}, _invalid{0}, _invalid_payload{0};
  std::atomic<size_t> _high_watermark{0};
  std::atomic<int64_t> _last_overflow_time_ns{0};
  std::atomic<uint64_t> _source_time_regressions{0}, _completion_time_regressions{0};
  std::atomic<uint64_t> _generation_epoch{0};
};

// Convert source A's line-origin clock to B's timestamp domain:
// t_common = t_source + offset_s + (t_source - reference_s) * drift_ppm * 1e-6.
// offset_s is the effective relative epoch + stable differential path-delay offset; uncertainty_s
// must include timestamp and independently-known path-delay uncertainty. This is not absolute
// RF-to-pixel latency. See FUSION_TIMESTAMP_CALIBRATION.md for field semantics and evidence gates.
// Calibration is explicit; an uncalibrated/default object is invalid.
struct FusionClockCalibration {
  double offset_s = 0;
  double drift_ppm = 0;
  double reference_s = 0;
  double uncertainty_s = 0;
  bool valid = false;
  double to_common(double source_s) const noexcept;
};

enum class FusionPairStatus { Pair, NeedMore, DroppedMismatch, DroppedSkew, InvalidClock };
struct FusionLinePair {
  const FusionLineRecord *a = nullptr;
  const FusionLineRecord *b = nullptr;
  double common_time_a_s = 0;
  double common_time_b_s = 0;
  double skew_s = 0;
  double uncertainty_s = 0;
  // Completion timestamps are mapped into the same B source-clock domain as common_time_*.
  // Host callback-arrival timestamps remain the separate freshness clock.
  double common_completion_time_a_s = 0;
  double common_completion_time_b_s = 0;
};

// Called only by the fusion consumer. Pair pointers remain valid until consume_pair() returns.
template <size_t Capacity>
class FusionLinePairer {
 public:
  struct Config {
    double max_skew_s = 0.0015;
    double max_uncertainty_s = 0.0005;
    double max_age_s = 0.050;
  };
  FusionLinePairer(FusionLineQueue<Capacity> &a, FusionLineQueue<Capacity> &b,
                  FusionClockCalibration a_clock)
      : _a(a), _b(b), _clock(a_clock), _cfg{},
        _a_epoch(a.generation_epoch()), _b_epoch(b.generation_epoch()) {}
  FusionLinePairer(FusionLineQueue<Capacity> &a, FusionLineQueue<Capacity> &b,
                  FusionClockCalibration a_clock, Config config)
      : _a(a), _b(b), _clock(a_clock), _cfg(config),
        _a_epoch(a.generation_epoch()), _b_epoch(b.generation_epoch()) {}
  void set_clock_calibration(FusionClockCalibration calibration) noexcept { _clock = calibration; }
  FusionPairStatus next(double now_s, FusionLinePair &out) noexcept {
    out = {};
    if (_pair_pending) return FusionPairStatus::NeedMore;
    if (!std::isfinite(now_s) || !std::isfinite(_cfg.max_skew_s) || _cfg.max_skew_s <= 0 ||
        !std::isfinite(_cfg.max_uncertainty_s) || _cfg.max_uncertainty_s < 0 ||
        !std::isfinite(_cfg.max_age_s) || _cfg.max_age_s <= 0)
      return FusionPairStatus::InvalidClock;
    if (!_clock.valid || !std::isfinite(_clock.offset_s) || !std::isfinite(_clock.drift_ppm) ||
        !std::isfinite(_clock.reference_s) || !std::isfinite(_clock.uncertainty_s) ||
        _clock.uncertainty_s < 0 || _clock.uncertainty_s > _cfg.max_uncertainty_s)
      return FusionPairStatus::InvalidClock;
    if (generation_epoch_changed()) return FusionPairStatus::DroppedMismatch;
    for (size_t attempts = 0; attempts < Capacity * 2; ++attempts) {
      const auto *a = _a.front();
      const auto *b = _b.front();
      if (!a || !b) return FusionPairStatus::NeedMore;
      // Evaluate both sides: short-circuiting here left the second generation snapshot stale
      // when both decoders restarted together, causing an unnecessary second flush on the next row.
      const bool a_changed = generation_changed(*a, _a_generation, _a_generation_known);
      const bool b_changed = generation_changed(*b, _b_generation, _b_generation_known);
      if (a_changed || b_changed) {
        _a.clear_consumer();
        _b.clear_consumer();
        return FusionPairStatus::DroppedMismatch;
      }
      if (!valid_record(*a) || !valid_record(*b)) {
        if (!valid_record(*a)) _a.pop(); else _b.pop();
        return FusionPairStatus::DroppedMismatch;
      }
      const double ta = _clock.to_common(a->source_time_s);
      const double tb = b->source_time_s;
      // Keep source-origin and row-completion timestamps in the calibrated B clock domain.
      // The latter supplies the quality estimator's 'now'; host arrival is used only below
      // for freshness and must never be mixed with receiver-local timestamps.
      const double completion_a = _clock.to_common(a->completion_time_s);
      const double completion_b = b->completion_time_s;
      const double arrival_a = a->arrival_time_s;
      const double arrival_b = b->arrival_time_s;
      if (!std::isfinite(ta) || !std::isfinite(tb) ||
          !std::isfinite(completion_a) || !std::isfinite(completion_b) ||
          !std::isfinite(arrival_a) || !std::isfinite(arrival_b)) {
        _a.pop(); _b.pop();
        return FusionPairStatus::InvalidClock;
      }
      // Source timestamps are compared only after the explicit A-to-B calibration.
      // Freshness and future checks use host callback-arrival timestamps, never a
      // receiver-local source clock compared directly with the host's steady clock.
      const bool a_arrival_invalid =
          now_s - arrival_a > _cfg.max_age_s ||
          arrival_a > now_s + _cfg.max_skew_s;
      const bool b_arrival_invalid =
          now_s - arrival_b > _cfg.max_age_s ||
          arrival_b > now_s + _cfg.max_skew_s;
      if (a_arrival_invalid || b_arrival_invalid) {
        if (a_arrival_invalid) _a.pop();
        if (b_arrival_invalid) _b.pop();
        return FusionPairStatus::DroppedSkew;
      }
      if (a->pal != b->pal || a->field_parity != b->field_parity ||
          a->picture_row != b->picture_row || a->pal_v_switched != b->pal_v_switched ||
          a->width != b->width) {
        // When both heads are in the same video standard/parity/width and their calibrated
        // source times are still within the pairing window, a small row-index mismatch is
        // a dropped/late callback inside one field. The row index is then the reliable
        // ordering signal: do not let residual clock-fit error discard the ahead lane and
        // move the two queues farther out of phase. For different fields (same parity can
        // recur two fields later), or a larger time separation, use calibrated time instead.
        const bool same_field_window = a->pal == b->pal &&
            a->field_parity == b->field_parity &&
            a->pal_v_switched == b->pal_v_switched &&
            a->width == b->width &&
            std::abs(ta - tb) <= _cfg.max_skew_s + _clock.uncertainty_s;
        if (same_field_window && a->picture_row != b->picture_row) {
          if (a->picture_row < b->picture_row) _a.pop(); else _b.pop();
        } else {
          // The older calibrated row cannot become a match for the row at the other head.
          if (ta <= tb) _a.pop(); else _b.pop();
        }
        return FusionPairStatus::DroppedMismatch;
      }
      const double skew = ta - tb;
      if (std::abs(skew) + _clock.uncertainty_s > _cfg.max_skew_s) {
        if (ta <= tb) _a.pop(); else _b.pop();
        return FusionPairStatus::DroppedSkew;
      }
      // A producer can restart while the pair is being checked. Recheck immediately before
      // exposing borrowed row pointers so a concurrent generation boundary cannot leak stale data.
      if (generation_epoch_changed()) return FusionPairStatus::DroppedMismatch;
      out = {a, b, ta, tb, skew, _clock.uncertainty_s, completion_a, completion_b};
      _pair_pending = true;
      return FusionPairStatus::Pair;
    }
    return FusionPairStatus::NeedMore;
  }
  // Call after processing the borrowed rows and before publishing fused output. False means a
  // producer observed a generation boundary while the pair was in flight; discard that output.
  bool consume_pair() noexcept {
    if (!_pair_pending) return false;
    if (generation_epoch_changed()) {
      _pair_pending = false;
      return false;
    }
    _a.pop();
    _b.pop();
    _pair_pending = false;
    // Catch a restart racing with the release itself. The caller must publish only on true.
    if (generation_epoch_changed()) return false;
    return true;
  }
 private:
  bool generation_epoch_changed() noexcept {
    const uint64_t a_epoch = _a.generation_epoch();
    const uint64_t b_epoch = _b.generation_epoch();
    if (a_epoch == _a_epoch && b_epoch == _b_epoch) return false;
    _a_epoch = a_epoch;
    _b_epoch = b_epoch;
    _a.clear_consumer();
    _b.clear_consumer();
    _a_generation_known = false;
    _b_generation_known = false;
    return true;
  }
  static bool generation_changed(const FusionLineRecord &r,
                                 std::pair<uint64_t, uint64_t> &known,
                                 bool &has_known) noexcept {
    const std::pair<uint64_t, uint64_t> current{r.input_generation, r.decoder_generation};
    if (!has_known) { known = current; has_known = true; return false; }
    if (known == current) return false;
    known = current;
    return true;
  }
  static bool valid_record(const FusionLineRecord &r) noexcept {
    return r.valid && r.width > 0 && r.width <= kFusionLineMaxWidth &&
      r.field_parity >= 0 && r.field_parity <= 1 && r.picture_row >= 0 &&
      std::isfinite(r.source_time_s) && std::isfinite(r.completion_time_s) &&
      r.completion_time_s >= r.source_time_s;
  }
  FusionLineQueue<Capacity> &_a, &_b;
  FusionClockCalibration _clock;
  Config _cfg;
  std::pair<uint64_t, uint64_t> _a_generation{}, _b_generation{};
  bool _a_generation_known = false, _b_generation_known = false;
  bool _pair_pending = false;
  uint64_t _a_epoch = 0, _b_epoch = 0;
};
}  // namespace kp
