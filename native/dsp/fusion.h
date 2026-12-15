// SDR FPV: post-decoder hard pixel-region selector prototype.
// Selects complete RGBX pixels from one already-registered source per region.
// This module does not perform synchronization, quality estimation, or pixel blending.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace kp::fusion {

struct SourceLine {
  // Borrowed RGBX pixels in the shared, registered output coordinate system; valid for this call.
  std::span<const uint32_t> pixels;
  // One normalized quality score [0, 1] and hard eligibility flag per output region.
  std::span<const float> quality;
  std::span<const uint8_t> eligible;
};

struct SelectorOptions {
  int region_pixels = 4;
  float switch_margin = 0.05f;
  unsigned switch_dwell_lines = 2;
};

class RegionSelector {
public:
  explicit RegionSelector(SelectorOptions options = {});

  // Fuse one pair of corresponding, already-registered lines.
  // quality values are caller-computed and comparable between sources in [0, 1].
  // Returns false for malformed inputs; output is not modified in that case.
  // Output may alias either source pixel span, including partial overlap.
  bool fuse(const SourceLine &a, const SourceLine &b, std::span<uint32_t> output);

  // Call once during runtime setup for the output width to avoid vector allocation on the first live line.
  void prepare(std::size_t width);
  void reset();

  // Number of output pixels currently selected from source 0 (A) or 1 (B).
  // The count reflects the selector's actual per-region decisions for its last row.
  std::size_t selected_pixels(int source) const noexcept;

private:
  struct RegionState {
    int selected = -1;
    int challenger = -1;
    unsigned challenger_lines = 0;
  };

  SelectorOptions _options;
  std::size_t _width = 0;
  std::vector<RegionState> _regions;
};

}  // namespace kp::fusion
