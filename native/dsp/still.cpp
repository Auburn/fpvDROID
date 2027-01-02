#include "still.h"

#include <array>
#include <cmath>
#include <cstddef>

namespace kp {

Still still_of(const uint8_t *rgbx, int w, int h, double aspect) {
  const int rows = static_cast<int>(std::lround(kStillWidth / aspect));
  Still out(static_cast<size_t>(kStillWidth) * rows * 4, 0xff);
  uint8_t *to = out.data();
  for (int y = 0; y < rows; y++) {
    const int y0 = y * h / rows, y1 = (y + 1) * h / rows;
    for (int x = 0; x < kStillWidth; x++, to += 4) {
      const int x0 = x * w / kStillWidth, x1 = (x + 1) * w / kStillWidth;
      std::array<unsigned, 3> sum{};
      for (int sy = y0; sy < y1; sy++)
        for (int sx = x0; sx < x1; sx++)
          for (size_t k = 0; k < 3; k++) sum[k] += rgbx[(static_cast<size_t>(sy) * w + sx) * 4 + k];
      const unsigned n = static_cast<unsigned>((x1 - x0) * (y1 - y0));
      for (size_t k = 0; k < 3; k++) to[k] = static_cast<uint8_t>((sum[k] + n / 2) / n);
    }
  }
  return out;
}

}  // namespace kp
