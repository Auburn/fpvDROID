// What a decoder was begun with: an H.265 picture's sequence parameter set, to see when the video's size or mode changes.
#pragma once
#include <algorithm>
#include <cstdint>
#include <vector>

namespace app {
// The set's bytes, empty where the picture brings none. The sets lead the picture, so only its start is looked through.
inline std::vector<uint8_t> sps_of(const std::vector<uint8_t> &d) {
  static const uint8_t start[3] = {0, 0, 1};
  const auto end = d.begin() + std::ptrdiff_t(std::min<size_t>(d.size(), 512));
  for (auto i = std::search(d.begin(), end, start, start + 3); i != end; i = std::search(i + 3, end, start, start + 3)) {
    if (end - i < 5 || ((i[3] >> 1) & 63) != 33) continue;
    auto stop = std::search(i + 3, end, start, start + 3);
    while (stop > i + 3 && !stop[-1]) --stop;
    return std::vector<uint8_t>(i + 3, stop);
  }
  return {};
}
}  // namespace app
