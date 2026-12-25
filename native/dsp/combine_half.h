// fpvDROID: combining in 16-bit floats (half.h; Combiner::combine_block has the block this is the loop of). Eight
// samples to a NEON register where 32-bit floats are four. arm64 only.
#pragma once
#if defined(__aarch64__)
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

#include "bank_paths.h"
#include "combine.h"
#include "half.h"

namespace kp::combine_half {
using namespace half;

// Eight numbers t steps up a ramp, k + t * dk.
KP_HALF_INLINE static float16x8_t eight_at(float32x4_t t, const float *k, const float *dk) {
  const float32x4_t lo = vfmaq_f32(vld1q_f32(k), t, vld1q_f32(dk)), hi = vfmaq_f32(vld1q_f32(k + 4), t, vld1q_f32(dk + 4));
  return vcvt_high_f16_f32(vcvt_f16_f32(lo), hi);
}

// The block's n samples (a multiple of 8) combined as w has it (Combiner::Ramp), into r + j q: path A's of the bank's words
// from a on, path B's of those from b on (kApart: not the same ones). Returns what path A's samples add up to, by their
// places (adapter_lines.h), and B's. (Straight from the words: unpacked into arrays first, they are stored and loaded once
// more, and all this takes half as long again. 12 bits are exact as a 16-bit float.)
template <bool kApart>
KP_HALF_CODE std::array<AdapterLines::Places, 2> weighted(const uint8_t *a, const uint8_t *b, size_t n,
                                                          const Combiner::Ramp &w, uint16_t *__restrict r,
                                                          uint16_t *__restrict q) {
  constexpr size_t kStill = Combiner::kStill;
  static_assert(kStill % 8 == 0 && AdapterLines::kPlaces == 8);
  const float32x4_t w0 = {w.a.real(), w.a.imag(), w.b.real(), w.b.imag()};
  const float32x4_t dw = {w.da.real(), w.da.imag(), w.db.real(), w.db.imag()};
  float32x4_t t = vdupq_n_f32(0.5f * (kStill + 1));
  int32x4_t sums[4][2] = {};  // of A's I and Q, B's: places 0 to 3, 4 to 7
  for (size_t i = 0; i < n; t = vaddq_f32(t, vdupq_n_f32(kStill))) {
    const float16x4_t v = vcvt_f16_f32(vfmaq_f32(w0, t, dw));
    const float16x8_t kr = eight_at(t, w.k.re, w.dk.re), ki = eight_at(t, w.k.im, w.dk.im);
    for (const size_t end = std::min(i + kStill, n); i < end; i += 8) {
      const int16x8x4_t x = eight_words<kApart>(a + 8 * i, b + 8 * i);
      for (int c = 0; c < 4; c++)
        sums[c][0] = vaddw_s16(sums[c][0], vget_low_s16(x.val[c])), sums[c][1] = vaddw_high_s16(sums[c][1], x.val[c]);
      const float16x8_t ar = vcvtq_n_f16_s16(x.val[0], 4), ai = vcvtq_n_f16_s16(x.val[1], 4);
      const float16x8_t br = vcvtq_n_f16_s16(x.val[2], 4), bi = vcvtq_n_f16_s16(x.val[3], 4);
      const float16x8_t re = vfmsq_lane_f16(vfmaq_lane_f16(kr, ar, v, 0), ai, v, 1);
      const float16x8_t im = vfmaq_lane_f16(vfmaq_lane_f16(ki, ai, v, 0), ar, v, 1);
      store8h(r + i, vfmsq_lane_f16(vfmaq_lane_f16(re, br, v, 2), bi, v, 3));
      store8h(q + i, vfmaq_lane_f16(vfmaq_lane_f16(im, bi, v, 2), br, v, 3));
    }
  }
  std::array<AdapterLines::Places, 2> all;
  for (int c = 0; c < 4; c++)
    for (int h = 0; h < 2; h++)
      vst1q_f32((c % 2 ? all[c / 2].im : all[c / 2].re) + 4 * h, vcvtq_n_f32_s32(sums[c][h], 4));  // (in counts)
  return all;
}

}  // namespace kp::combine_half
#endif
