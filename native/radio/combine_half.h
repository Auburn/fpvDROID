// fpvDROID radio: the loops of combining in 16-bit floats (half.h; Combiner::combine_block has the block they are the
// steps of). Eight samples to a NEON register where 32-bit floats are four. arm64 only.
// Of these loops the turning of the integers into floats costs the most (on a Cortex-A75 4 cycles for eight, where a
// multiply-add of eight is 1), so each sample is turned once and kept.
#pragma once
#if defined(__aarch64__)
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "combine.h"
#include "half.h"

namespace kp::combine_half {
using namespace half;

// What a path's block needs before its moments: the mean of its real and imaginary parts, and the largest size of
// either.
struct Extent {
  float r, i;
  int top;
};
inline Extent extent(const int16_t *__restrict r, const int16_t *__restrict q, size_t n) {
  int32x4_t sr = vdupq_n_s32(0), sq = sr;
  int16x8_t top = vdupq_n_s16(0);
  for (size_t i = 0; i < n; i += 8) {
    const int16x8_t a = vld1q_s16(r + i), b = vld1q_s16(q + i);
    sr = vpadalq_s16(sr, a), sq = vpadalq_s16(sq, b);
    top = vmaxq_s16(top, vmaxq_s16(vabsq_s16(a), vabsq_s16(b)));
  }
  const float in = static_cast<float>(n);
  return {static_cast<float>(vaddvq_s32(sr)) / in, static_cast<float>(vaddvq_s32(sq)) / in, vmaxvq_s16(top)};
}

// The unit (in counts, a power of two) a path's block is counted in: the largest no larger than its largest value
// (top) or the DC taken off it (r, i), whichever is the larger. The DC counts because it is of the blocks before as
// well: a strong carrier can leave one far over the noise the path has gone to since. So a sample less its DC is under
// 4 units in I and in Q, its fourth power under 1024, and the eight of those that a 16-bit sum takes (kRun) well under
// the 65504 it holds. (In a unit of the samples' alone those sums ran over, and the estimates never came back.)
inline float unit(int top, float r, float i) {
  const int most = std::max({top, static_cast<int>(std::fabs(r)), static_cast<int>(std::fabs(i)), 1});
  return std::ldexp(1.f, 31 - __builtin_clz(static_cast<unsigned>(most)));
}

// The sums over a block of |a|^2, |a|^4, |b|^2, |b|^4 and a conj(b). Each is counted in 16-bit floats over kRun samples
// and those added up in 32-bit ones, so that a sum's rounding stays that of its terms.
inline constexpr size_t kRun = 64;
struct Sums {
  float a2, a4, b2, b4, cr, ci;
};
// The block's samples, each less its path's DC (dc: Combiner::_dc) and in its path's unit (ua, ub), into y, and their
// sums.
KP_HALF_CODE inline Sums moments(const int16_t *const x[4], size_t n, float ua, float ub, const float dc[4],
                                 uint16_t (*__restrict y)[Combiner::kBlock]) {
  const float sa = 1 / ua, sb = 1 / ub;
  const float16x8_t va = dup8h(sa), vb = dup8h(sb);
  const float16x8_t d0 = dup8h(-dc[0] * sa), d1 = dup8h(-dc[1] * sa), d2 = dup8h(-dc[2] * sb), d3 = dup8h(-dc[3] * sb);
  float32x4_t t[6];
  for (float32x4_t &v : t) v = vdupq_n_f32(0);
  for (size_t at = 0; at < n; at += kRun) {
    float16x8_t a2 = dup8h(0), a4 = a2, b2 = a2, b4 = a2, cr = a2, ci = a2;
    const size_t end = std::min(n, at + kRun);
    for (size_t i = at; i < end; i += 8) {
      const float16x8_t ar = vfmaq_f16(d0, vcvtq_f16_s16(vld1q_s16(x[0] + i)), va);
      const float16x8_t ai = vfmaq_f16(d1, vcvtq_f16_s16(vld1q_s16(x[1] + i)), va);
      const float16x8_t br = vfmaq_f16(d2, vcvtq_f16_s16(vld1q_s16(x[2] + i)), vb);
      const float16x8_t bi = vfmaq_f16(d3, vcvtq_f16_s16(vld1q_s16(x[3] + i)), vb);
      store8h(y[0] + i, ar), store8h(y[1] + i, ai), store8h(y[2] + i, br), store8h(y[3] + i, bi);
      const float16x8_t pa = vfmaq_f16(vmulq_f16(ar, ar), ai, ai), pb = vfmaq_f16(vmulq_f16(br, br), bi, bi);
      a2 = vaddq_f16(a2, pa), a4 = vfmaq_f16(a4, pa, pa);
      b2 = vaddq_f16(b2, pb), b4 = vfmaq_f16(b4, pb, pb);
      cr = vfmaq_f16(vfmaq_f16(cr, ar, br), ai, bi);
      ci = vfmsq_f16(vfmaq_f16(ci, ai, br), ar, bi);
    }
    const float16x8_t u[6] = {a2, a4, b2, b4, cr, ci};
    for (int k = 0; k < 6; k++) t[k] = vaddq_f32(t[k], halves_added(u[k]));
  }
  return {vaddvq_f32(t[0]), vaddvq_f32(t[1]), vaddvq_f32(t[2]), vaddvq_f32(t[3]), vaddvq_f32(t[4]), vaddvq_f32(t[5])};
}

// The block combined: r + j i = a y_a + (br + j bi) y_b, the weights w0 + (i + 1) dw at sample i.
KP_HALF_CODE inline void weighted(const uint16_t (*__restrict y)[Combiner::kBlock], size_t n, const float w0[3],
                                  const float dw[3], uint16_t *__restrict r, uint16_t *__restrict q) {
  constexpr __fp16 kCount[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  float16x8_t t = vld1q_f16(kCount);  // (whole numbers up to kBlock: exact)
  const float16x8_t eight = dup8h(8);
  const float16x8_t a0 = dup8h(w0[0]), r0 = dup8h(w0[1]), i0 = dup8h(w0[2]);
  const float16x8_t da = dup8h(dw[0]), dr = dup8h(dw[1]), di = dup8h(dw[2]);
  for (size_t i = 0; i < n; i += 8, t = vaddq_f16(t, eight)) {
    const float16x8_t ua = vfmaq_f16(a0, t, da), ur = vfmaq_f16(r0, t, dr), ui = vfmaq_f16(i0, t, di);
    const float16x8_t ar = load8h(y[0] + i), ai = load8h(y[1] + i), br = load8h(y[2] + i), bi = load8h(y[3] + i);
    store8h(r + i, vfmsq_f16(vfmaq_f16(vmulq_f16(ua, ar), ur, br), ui, bi));
    store8h(q + i, vfmaq_f16(vfmaq_f16(vmulq_f16(ua, ai), ur, bi), ui, br));
  }
}

}  // namespace kp::combine_half
#endif
