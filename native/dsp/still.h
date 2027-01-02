// fpvDROID: a small still of a decoder's picture, either system's: what a scan shows of a transmitter it found.
#pragma once
#include <cstdint>
#include <vector>

namespace kp {

// kStillWidth pixels across and as many rows as the picture's shape makes of that, 4 bytes a pixel (R, G, B, 0xff).
// Empty: none.
using Still = std::vector<uint8_t>;
constexpr int kStillWidth = 240;

// The w x h picture (4 bytes a pixel; at least kStillWidth across), which is shown `aspect` times as wide as high, whole:
// each pixel of the still the mean of those it stands for.
Still still_of(const uint8_t *rgbx, int w, int h, double aspect);

}  // namespace kp
