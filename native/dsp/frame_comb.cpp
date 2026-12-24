// fpvDROID decoder: brightness detail told from colour by the frame before. See frame_comb.h.
#include "frame_comb.h"

#include <algorithm>

#include "lanes.h"

namespace kp {

template <typename N> void FrameComb<N>::set(int rows, int width) {
  _n = (width + 15) / 16 * 8;
  _rows = rows;
  _before.assign(2 * static_cast<size_t>(rows) * 2 * static_cast<size_t>(_n), 0);
}

template <typename N> void FrameComb<N>::forget() {
  std::fill(_before.begin(), _before.end(), T{0});
}

template <typename N> void FrameComb<N>::line(int field, int row, T *qr, T *qi, float noise) {
  using V = typename N::V;
  const int at = field * _rows + row;
  T *br = before(at), *bi = br + _n;
  const float floor = std::max(kOverNoise * noise, kTurned);
  const V zero = N::all(0.f), one = N::all(1.f), slope = N::all(1.f / (1.f - kSum));
  const V least = N::all(floor), most = N::all(2 * floor), half = N::all(0.5f / floor);
  const int n = _n;
  N::run([=]() KP_LANE_FN {
    for (int x = 0; x < n; x += N::kN) {
      const V r = N::load(qr + x), i = N::load(qi + x);
      const V r0 = N::load(br + x), i0 = N::load(bi + x), dr = r - r0, di = i - i0, d2 = dr * dr + di * di;
      // (most of a picture has nothing in it that turned over: a sky, a wall)
      if (any_over(d2, least)) {
        const V sr = r + r0, si = i + i0, sum = (sr * sr + si * si) * N::over(vmax(d2, least));
        // how much of what is between the two is taken out: up to half
        const V share = vmax(vmin(d2, most) - least, zero) * half * vmin(vmax((one - sum) * slope, zero), one);
        N::store(qr + x, r - share * dr);
        N::store(qi + x, i - share * di);
      }
      N::store(br + x, r);
      N::store(bi + x, i);
    }
  });
  // The row of the line that comes next is fetched while the decoder does the rest of this one: what was kept a frame
  // ago is long out of the caches. (Waited for, it took as long as the rest of this pass: 8 to 9 % of the decoder's time
  // on an LG G7's big core in place of 4 to 5. Into the core's second cache: into its first it gained next to nothing.)
  const char *next = reinterpret_cast<const char *>(before((at + 1) % (2 * _rows)));
  for (size_t b = 0; b < 2 * static_cast<size_t>(_n) * sizeof(T); b += 64) __builtin_prefetch(next + b, 1, 2);
}

template class FrameComb<Lanes32>;
#if defined(__aarch64__)
template class FrameComb<Lanes16>;
#endif

}  // namespace kp
