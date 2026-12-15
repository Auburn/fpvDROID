#include "fusion_line_pipeline.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace kp::fusion {
namespace {
uint8_t luma(uint32_t pixel) noexcept {
  const auto *p = reinterpret_cast<const uint8_t *>(&pixel);
  return static_cast<uint8_t>((77u * p[0] + 150u * p[1] + 29u * p[2] + 128u) >> 8);
}
}

LineRegistrationResult register_decoded_lines(std::span<const uint32_t> a,
                                               std::span<const uint32_t> b,
                                               LineRegistrationOptions options) noexcept {
  LineRegistrationResult out{};
  if (a.size() < 32 || a.size() != b.size() || options.max_shift_pixels < 1 ||
      options.max_shift_pixels > 32 || !std::isfinite(options.max_mean_luma_error) ||
      options.max_mean_luma_error <= 0 || !std::isfinite(options.min_unique_gap) ||
      options.min_unique_gap <= 0 || a.size() <= static_cast<std::size_t>(2 * options.max_shift_pixels + 8))
    return out;

  const int width = static_cast<int>(a.size());
  const int margin = options.max_shift_pixels;
  float best = std::numeric_limits<float>::infinity();
  float second = std::numeric_limits<float>::infinity();
  int best_shift = 0;
  const int sample_step = std::max(1, width / 160);
  for (int shift = -margin; shift <= margin; ++shift) {
    uint64_t sum = 0;
    std::size_t count = 0;
    for (int x = margin; x < width - margin; x += sample_step) {
      sum += static_cast<uint64_t>(std::abs(static_cast<int>(luma(a[static_cast<std::size_t>(x)])) -
                                             static_cast<int>(luma(b[static_cast<std::size_t>(x + shift)]))));
      ++count;
    }
    if (!count) return out;
    const float error = static_cast<float>(static_cast<double>(sum) / count);
    if (error < best) { second = best; best = error; best_shift = shift; }
    else if (error < second) second = error;
  }

  // A solution at the search boundary is likely clipped by an insufficient search window.
  // A small best/second-best gap indicates a flat or repetitive line with ambiguous alignment.
  if (best_shift == -margin || best_shift == margin || best > options.max_mean_luma_error ||
      !std::isfinite(second) || second - best < options.min_unique_gap)
    return out;

  out.valid = true;
  out.b_offset_pixels = best_shift;
  out.overlap_x_a = margin;
  out.overlap_x_b = margin + best_shift;
  out.overlap_width = width - 2 * margin;
  out.mean_luma_error = best;
  out.confidence = std::clamp((second - best) / std::max(second, 1.0f), 0.0f, 1.0f);
  return out;
}

bool register_score_and_fuse_pair(const FusionLinePair &pair,
                                  double now_seconds,
                                  const QualityOptions &quality_options,
                                  const LineRegistrationOptions &registration_options,
                                  RegionSelector &selector,
                                  FusionLineWorkspace &workspace,
                                  std::span<uint32_t> output,
                                  FusionLineProcessResult &result) noexcept {
  result = {};
  if (!pair.a || !pair.b || !std::isfinite(now_seconds) ||
      !std::isfinite(pair.common_completion_time_a_s) ||
      !std::isfinite(pair.common_completion_time_b_s) ||
      pair.a->width <= 0 || pair.a->width != pair.b->width ||
      pair.a->width > kFusionLineMaxWidth || pair.a->field_parity != pair.b->field_parity ||
      pair.a->picture_row != pair.b->picture_row || pair.a->pal != pair.b->pal ||
      pair.a->pal_v_switched != pair.b->pal_v_switched ||
      !pair.a->samples_valid || !pair.b->samples_valid ||
      !pair.a->hsync_locked || !pair.b->hsync_locked || pair.a->holdover || pair.b->holdover ||
      !std::isfinite(pair.skew_s) || !std::isfinite(pair.uncertainty_s) || pair.uncertainty_s < 0 ||
      (quality_options.region_pixels != 2 && quality_options.region_pixels != 4 &&
       quality_options.region_pixels != 8 && quality_options.region_pixels != 16) ||
      !std::isfinite(quality_options.max_line_age_seconds) || quality_options.max_line_age_seconds <= 0 ||
      !std::isfinite(quality_options.max_holdover_age_seconds) || quality_options.max_holdover_age_seconds <= 0)
    return false;

  const auto a = std::span<const uint32_t>(pair.a->pixels.data(), static_cast<std::size_t>(pair.a->width));
  const auto b = std::span<const uint32_t>(pair.b->pixels.data(), static_cast<std::size_t>(pair.b->width));
  const auto registration = register_decoded_lines(a, b, registration_options);
  if (!registration.valid) return false;
  // Preserve registration diagnostics even if quality scoring later rejects the pair.
  result.registration_valid = true;
  result.registration_confidence = registration.confidence;
  result.registration_error = registration.mean_luma_error;

  LineQualityMetadata ma{}, mb{};
  const auto fill = [&](LineQualityMetadata &m, const FusionLineRecord &r, double t) {
    m.samples_valid = r.samples_valid;
    m.identity_valid = true;
    m.registration_valid = true;
    m.sync_locked = r.hsync_locked;
    m.holdover = r.holdover;
    // The source API currently supplies only a holdover boolean, not its age. Do not invent
    // an age: direct hsync lock is eligible; holdover-only rows fail the estimator's freshness gate.
    m.holdover_age_seconds = r.hsync_locked ? 0.0 : std::numeric_limits<double>::max();
    m.colour_valid = r.colour_valid;
    m.pal = r.pal;
    m.pal_v_switch_compatible = true; // the pairer has already required matching PAL V-switch identity
    m.pal_v_switched = r.pal_v_switched;
    m.source_line_time_valid = true;
    m.source_line_time_seconds = t;
    m.field_parity = r.field_parity;
    m.picture_row = r.picture_row;
  };
  fill(ma, *pair.a, pair.common_time_a_s);
  fill(mb, *pair.b, pair.common_time_b_s);
  QualityOptions options = quality_options;
  // Quality timestamps are in the calibrated B source-clock domain, not the host clock.
  // The pairer independently enforces freshness using host callback-arrival timestamps.
  options.now_seconds = std::max(pair.common_completion_time_a_s,
                                 pair.common_completion_time_b_s);

  const std::size_t width = static_cast<std::size_t>(registration.overlap_width);
  const auto pixels_a = a.subspan(static_cast<std::size_t>(registration.overlap_x_a), width);
  const auto pixels_b = b.subspan(static_cast<std::size_t>(registration.overlap_x_b), width);
  const std::size_t regions = 1 + (width - 1) / static_cast<std::size_t>(options.region_pixels);
  if (regions > FusionLineWorkspace::kMaxRegions || output.size() < width) return false;
  RegionFusionWorkspace scratch{
      std::span<RegionQuality>(workspace.scores_a).first(regions),
      std::span<RegionQuality>(workspace.scores_b).first(regions),
      std::span<float>(workspace.quality_a).first(regions),
      std::span<float>(workspace.quality_b).first(regions),
      std::span<uint8_t>(workspace.eligible_a).first(regions),
      std::span<uint8_t>(workspace.eligible_b).first(regions)};
  if (!score_and_fuse_lines(selector, pixels_a, ma, pixels_b, mb, options, scratch, output.first(width)))
    return false;
  result.selected_a_pixels = selector.selected_pixels(0);
  result.selected_b_pixels = selector.selected_pixels(1);

  result.valid = true;
  result.output_width = static_cast<int>(width);
  result.overlap_x_a = registration.overlap_x_a;
  result.b_offset_pixels = registration.b_offset_pixels;
  result.registration_confidence = registration.confidence;
  result.registration_error = registration.mean_luma_error;
  result.pair_skew_s = static_cast<float>(pair.skew_s);
  result.pair_uncertainty_s = static_cast<float>(pair.uncertainty_s);
  return true;
}
}  // namespace kp::fusion
