#include "osd_font.h"

#include <cstdlib>

namespace kp::desk {

std::optional<Bitmap> read_bmp(const uint8_t *file, size_t bytes) {
  const auto u32 = [file](size_t at) {
    return uint32_t(file[at]) | uint32_t(file[at + 1]) << 8 | uint32_t(file[at + 2]) << 16 |
           uint32_t(file[at + 3]) << 24;
  };
  constexpr size_t kHeaders = 14 + 40;  // BITMAPFILEHEADER, BITMAPINFOHEADER
  if (!file || bytes < kHeaders || file[0] != 'B' || file[1] != 'M' || u32(14) < 40) return std::nullopt;
  const uint32_t from = u32(10), bits = u32(28) & 0xffff, compression = u32(30);
  const int32_t w = static_cast<int32_t>(u32(18)), h = static_cast<int32_t>(u32(22));  // h < 0: line 0 comes first
  constexpr int32_t kMost = 1 << 14;
  if (w <= 0 || w > kMost || h == 0 || h > kMost || h < -kMost || (bits != 24 && bits != 32) || compression != 0)
    return std::nullopt;
  const size_t each = bits / 8, line = (size_t(w) * each + 3) / 4 * 4, lines = size_t(std::abs(h));
  if (from > bytes || (bytes - from) / line < lines) return std::nullopt;
  Bitmap b{w, static_cast<int>(lines), std::vector<uint32_t>(size_t(w) * lines)};
  for (size_t y = 0; y < lines; y++) {
    const uint8_t *p = file + from + line * (h > 0 ? lines - 1 - y : y);
    for (size_t x = 0; x < size_t(w); x++, p += each)
      b.argb[y * size_t(w) + x] = 0xff000000u | uint32_t(p[2]) << 16 | uint32_t(p[1]) << 8 | p[0];
  }
  return b;
}

}  // namespace kp::desk
