// FUS-008: bounded horizontal registration and selector adapter for paired decoded rows.
// Original SDR FPV implementation. This stage never feeds timing corrections back to either decoder.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include "fusion.h"
#include "fusion_line_pairer.h"
#include "fusion_quality.h"

namespace kp::fusion {

struct LineRegistrationOptions {
  int max_shift_pixels = 8;
  float max_mean_luma_error = 18.0f;
  float min_unique_gap = 0.75f;
};

struct LineRegistrationResult {
  bool valid = false;
  int b_offset_pixels = 0;  // compare A[x] with B[x + b_offset_pixels]
  int overlap_x_a = 0;
  int overlap_x_b = 0;
  int overlap_width = 0;
  float mean_luma_error = 0;
  float confidence = 0;
};

// Searches a small bounded horizontal offset. Flat/ambiguous rows and boundary solutions are rejected.
LineRegistrationResult register_decoded_lines(std::span<const uint32_t> a,
                                               std::span<const uint32_t> b,
                                               LineRegistrationOptions options = {}) noexcept;

struct FusionLineWorkspace {
  static constexpr std::size_t kMaxRegions = (kFusionLineMaxWidth + 1) / 2;
  std::array<RegionQuality, kMaxRegions> scores_a{}, scores_b{};
  std::array<float, kMaxRegions> quality_a{}, quality_b{};
  std::array<uint8_t, kMaxRegions> eligible_a{}, eligible_b{};
};

struct FusionLineProcessResult {
  bool valid = false;
  int output_width = 0;
  int overlap_x_a = 0;
  int b_offset_pixels = 0;
  float registration_confidence = 0;
  float registration_error = 0;
  double pair_skew_s = 0;
  double pair_uncertainty_s = 0;
  // Registration can succeed even when the subsequent quality gate rejects fusion.
  bool registration_valid = false;
  // Exact source pixel counts selected for the last fused overlap row.
  std::size_t selected_a_pixels = 0;
  std::size_t selected_b_pixels = 0;
};

// Processes one already-paired row. The output is the registered overlap, left-aligned at x=0.
// Holdover rows are conservatively ineligible because CompletedLine does not yet expose holdover age.
bool register_score_and_fuse_pair(const FusionLinePair &pair,
                                  double now_seconds,
                                  const QualityOptions &quality_options,
                                  const LineRegistrationOptions &registration_options,
                                  RegionSelector &selector,
                                  FusionLineWorkspace &workspace,
                                  std::span<uint32_t> output,
                                  FusionLineProcessResult &result) noexcept;

}  // namespace kp::fusion
