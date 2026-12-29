// The scan tile's decoded image, carried over JNI as width, height (little-endian uint32), then RGBA pixels.
#pragma once
#include <cstddef>
#include <cstdint>

namespace kp {
constexpr uint32_t kScanPictureWidth = 240;
constexpr uint32_t kScanPictureHeight = 180;
constexpr size_t kScanPictureHeaderBytes = 2 * sizeof(uint32_t);
}  // namespace kp
