// FUS-008: bounded runtime coordinator for paired decoded rows and safe single-source output.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>

#include "fusion_line_pipeline.h"
#include "fusion_live_clock_lock.h"

namespace kp::fusion {

enum class FusionRuntimeOutput { None, Fused, SingleA, SingleB };

struct FusionRuntimeConfig {
  FusionLinePairer<8>::Config pairing{};
  QualityOptions quality{};
  LineRegistrationOptions registration{};
  SelectorOptions selector{};
  double max_pair_wait_seconds = 0.003;
  double max_single_age_seconds = 0.050;
};

struct FusionRuntimeResult {
  FusionRuntimeOutput output = FusionRuntimeOutput::None;
  int width = 0;
  double source_age_seconds = 0;
  bool pal = false;
  int field_parity = -1;
  uint64_t field_sequence = 0;
  int64_t picture_row = -1;
  uint64_t input_generation = 0;
  uint64_t decoder_generation = 0;
  double source_time_seconds = 0;
  FusionLineProcessResult fusion{};
};

struct FusionRuntimeDiagnostics {
  uint64_t fused_rows = 0;
  uint64_t fallback_a_rows = 0;
  uint64_t fallback_b_rows = 0;
  // Cumulative output pixels attributed to each source since this runtime was created.
  // Fused counts use the selector's actual per-region decisions; fallback counts use full rows.
  uint64_t fused_a_pixels = 0;
  uint64_t fused_b_pixels = 0;
  uint64_t fallback_a_pixels = 0;
  uint64_t fallback_b_pixels = 0;
  // Rolling one-second output contribution, refreshed on every process() call.
  uint64_t window_a_pixels = 0;
  uint64_t window_b_pixels = 0;
  uint64_t no_output_rows = 0;
  uint64_t registration_rejections = 0;
  uint64_t pair_rejections = 0;
  uint64_t stale_fallback_rejections = 0;
  uint64_t holdover_rejections = 0;
  uint64_t skew_rejections = 0;
  uint64_t mismatch_rejections = 0;
  uint64_t invalid_clock_rejections = 0;
  uint64_t fallback_wait_expiries = 0;
  uint64_t fallback_without_eligible_source = 0;
  uint64_t registration_fallbacks = 0;
  double last_pair_skew_s = 0;
  double maximum_absolute_pair_skew_s = 0;
  double last_pair_age_a_s = 0;
  double last_pair_age_b_s = 0;
  double last_clock_offset_s = 0;
  double last_clock_drift_ppm = 0;
  double last_clock_uncertainty_s = 0;
  uint64_t clock_observations = 0;
  uint64_t clock_rejections = 0;
  bool last_registration_valid = false;
  float last_registration_confidence = 0;
  float last_registration_error = 0;
};

// One fusion worker consumes two independently-fed decoder callbacks. push_a/push_b are
// bounded, non-waiting SPSC producer operations. process() is single-consumer only.
// The runtime owns all row storage and stages output until pair ownership is successfully
// released, so a concurrent decoder restart cannot publish a stale fused row.
class FusionLineRuntime {
 public:
  static constexpr std::size_t kQueueCapacity = 8;

  explicit FusionLineRuntime(FusionClockCalibration a_to_b,
                             FusionRuntimeConfig config = {});

  bool push_a(const CompletedLine &line, double arrival_time_s = std::numeric_limits<double>::quiet_NaN()) noexcept {
    return _a.push(line, arrival_time_s);
  }
  bool push_b(const CompletedLine &line, double arrival_time_s = std::numeric_limits<double>::quiet_NaN()) noexcept {
    return _b.push(line, arrival_time_s);
  }

  // Returns None when no fresh, trustworthy row is available. Does not wait or allocate.
  FusionRuntimeResult process(double now_seconds, std::span<uint32_t> output) noexcept;

  const FusionRuntimeDiagnostics &diagnostics() const noexcept { return _diagnostics; }
  FusionClockLockStatus clock_lock_status(double now_seconds) noexcept { return _live_clock.status(now_seconds); }
  size_t queue_depth_a() const noexcept { return _a.size(); }
  size_t queue_depth_b() const noexcept { return _b.size(); }
  uint64_t overflow_a() const noexcept { return _a.overflow_count(); }
  uint64_t overflow_b() const noexcept { return _b.overflow_count(); }
  size_t queue_high_water_a() const noexcept { return _a.high_watermark(); }
  size_t queue_high_water_b() const noexcept { return _b.high_watermark(); }
  int64_t last_overflow_time_a_ns() const noexcept { return _a.last_overflow_time_ns(); }
  int64_t last_overflow_time_b_ns() const noexcept { return _b.last_overflow_time_ns(); }
  uint64_t invalid_payload_a() const noexcept { return _a.invalid_payload_count(); }
  uint64_t invalid_payload_b() const noexcept { return _b.invalid_payload_count(); }
  uint64_t source_time_regressions_a() const noexcept { return _a.source_time_regression_count(); }
  uint64_t source_time_regressions_b() const noexcept { return _b.source_time_regression_count(); }
  uint64_t completion_time_regressions_a() const noexcept { return _a.completion_time_regression_count(); }
  uint64_t completion_time_regressions_b() const noexcept { return _b.completion_time_regression_count(); }

 private:
  struct ContributionBucket {
    int64_t slot = -1;
    uint64_t a_pixels = 0;
    uint64_t b_pixels = 0;
  };

  struct Candidate {
    const FusionLineRecord *row = nullptr;
    double common_completion_time = 0;
    bool valid = false;
  };

  Candidate candidate(const FusionLineRecord *row, double now) const noexcept;
  void record_contribution(double now_seconds, uint64_t a_pixels, uint64_t b_pixels) noexcept;
  bool copy_candidate(const Candidate &candidate, std::span<uint32_t> output,
                      FusionRuntimeResult &result, FusionRuntimeOutput source) noexcept;
  FusionRuntimeResult fallback(double now, std::span<uint32_t> output,
                               bool force, uint64_t expected_a_epoch,
                               uint64_t expected_b_epoch) noexcept;

  FusionLineQueue<kQueueCapacity> _a;
  FusionLineQueue<kQueueCapacity> _b;
  FusionClockCalibration _a_to_b;
  FusionLiveClockLock _live_clock{};
  bool _use_live_clock_lock = false;
  uint64_t _clock_a_epoch = 0, _clock_b_epoch = 0;
  FusionRuntimeConfig _config;
  FusionLinePairer<kQueueCapacity> _pairer;
  RegionSelector _selector;
  FusionLineWorkspace _workspace{};
  std::array<uint32_t, kFusionLineMaxWidth> _staging{};
  static constexpr std::size_t kContributionBuckets = 100;  // 100 x 10 ms = 1 s
  std::array<ContributionBucket, kContributionBuckets> _contribution_buckets{};
  int64_t _next_contribution_slot = -1;
  FusionRuntimeDiagnostics _diagnostics{};
};

}  // namespace kp::fusion
