// fpvDROID radio: the loops of combining in 16-bit floats (half.h; Combiner::combine_block has the block they are the
// steps of). Eight samples to a NEON register where 32-bit floats are four. arm64 only.
#pragma once
#if defined(__aarch64__)
#include <cstddef>
#include <cstdint>

#include "combine.h"
#include "half.h"

namespace kp::combine_half {
using namespace half;

// The mean of n of the ADC's integers.
inline float mean(const int16_t *x, size_t n) {
  int32x4_t s = vdupq_n_s32(0);
  for (size_t i = 0; i < n; i += 8) s = vpadalq_s16(s, vld1q_s16(x + i));
  return static_cast<float>(vaddvq_s32(s)) / static_cast<float>(n);
}

// The block combined: r + j i = a (x_a - its DC) + b (x_b - its DC), the weights moving in a line from `from` to `to`
// over the block's n samples. x: A's I and Q, then B's; dc: as Combiner::_dc. What the DCs come to is such a line too,
// and goes in as one number a sample. (The integers are exact as 16-bit floats, and so are the counts of samples.)
KP_HALF_CODE inline void weighted(const int16_t *const x[4], size_t n, const float dc[4], const AntennaWeights::Pair &from,
                                  const AntennaWeights::Pair &to, uint16_t *__restrict r, uint16_t *__restrict q) {
  const float per = 1 / static_cast<float>(n);
  const cf da = (to.a - from.a) * per, db = (to.b - from.b) * per, ca(dc[0], dc[1]), cb(dc[2], dc[3]);
  const cf k = -(from.a * ca + from.b * cb), dk = -(da * ca + db * cb);
  constexpr __fp16 kCount[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  float16x8_t t = vld1q_f16(kCount);
  const float16x8_t eight = dup8h(8);
  const float16x8_t ar0 = dup8h(from.a.real()), ai0 = dup8h(from.a.imag()), br0 = dup8h(from.b.real());
  const float16x8_t bi0 = dup8h(from.b.imag()), kr0 = dup8h(k.real()), ki0 = dup8h(k.imag());
  const float16x8_t dar = dup8h(da.real()), dai = dup8h(da.imag()), dbr = dup8h(db.real());
  const float16x8_t dbi = dup8h(db.imag()), dkr = dup8h(dk.real()), dki = dup8h(dk.imag());
  const int16_t *const xar = x[0], *const xai = x[1], *const xbr = x[2], *const xbi = x[3];
  for (size_t i = 0; i < n; i += 8, t = vaddq_f16(t, eight)) {
    const float16x8_t ar = vcvtq_f16_s16(vld1q_s16(xar + i)), ai = vcvtq_f16_s16(vld1q_s16(xai + i));
    const float16x8_t br = vcvtq_f16_s16(vld1q_s16(xbr + i)), bi = vcvtq_f16_s16(vld1q_s16(xbi + i));
    const float16x8_t war = vfmaq_f16(ar0, t, dar), wai = vfmaq_f16(ai0, t, dai);
    const float16x8_t wbr = vfmaq_f16(br0, t, dbr), wbi = vfmaq_f16(bi0, t, dbi);
    const float16x8_t re = vfmsq_f16(vfmaq_f16(vfmaq_f16(kr0, t, dkr), war, ar), wai, ai);
    const float16x8_t im = vfmaq_f16(vfmaq_f16(vfmaq_f16(ki0, t, dki), war, ai), wai, ar);
    store8h(r + i, vfmsq_f16(vfmaq_f16(re, wbr, br), wbi, bi));
    store8h(q + i, vfmaq_f16(vfmaq_f16(im, wbr, bi), wbi, br));
  }
}

}  // namespace kp::combine_half
#endif
