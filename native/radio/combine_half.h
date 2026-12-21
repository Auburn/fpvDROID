// fpvDROID radio: the loops of combining in 16-bit floats (half.h; Combiner::combine_half has the block they are the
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
// either (as bits: no less than it, under twice it).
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
// The power of two that brings a block whose largest value is `top` to between 1 and 2.
inline float unit(int top) { return std::ldexp(1.f, __builtin_clz(static_cast<unsigned>(std::max(top, 1))) - 31); }

// Six sums over a block, each counted in 16-bit floats over kRun samples and then added up in 32-bit ones, so that a
// sum's rounding stays that of its terms.
inline constexpr size_t kRun = 64;
struct Sums6 {
  float v[6];
};
// The block's samples, each path's times its `s` and less its DC (d: times s already), into y, and the sums over them
// of |a|^2, |a|^4, |b|^2, |b|^4 and a conj(b).
KP_HALF_CODE inline Sums6 moments_half(const int16_t *const x[4], size_t n, const float s[2], const float d[4],
                                       uint16_t (*__restrict y)[Combiner::kBlock]) {
  const float16x8_t sa = dup8h(s[0]), sb = dup8h(s[1]);
  const float16x8_t d0 = dup8h(-d[0]), d1 = dup8h(-d[1]), d2 = dup8h(-d[2]), d3 = dup8h(-d[3]);
  float32x4_t t[6];
  for (float32x4_t &v : t) v = vdupq_n_f32(0);
  for (size_t at = 0; at < n; at += kRun) {
    float16x8_t a2 = dup8h(0), a4 = a2, b2 = a2, b4 = a2, cr = a2, ci = a2;
    const size_t end = std::min(n, at + kRun);
    for (size_t i = at; i < end; i += 8) {
      const float16x8_t ar = vfmaq_f16(d0, vcvtq_f16_s16(vld1q_s16(x[0] + i)), sa);
      const float16x8_t ai = vfmaq_f16(d1, vcvtq_f16_s16(vld1q_s16(x[1] + i)), sa);
      const float16x8_t br = vfmaq_f16(d2, vcvtq_f16_s16(vld1q_s16(x[2] + i)), sb);
      const float16x8_t bi = vfmaq_f16(d3, vcvtq_f16_s16(vld1q_s16(x[3] + i)), sb);
      store8h(y[0] + i, ar), store8h(y[1] + i, ai), store8h(y[2] + i, br), store8h(y[3] + i, bi);
      const float16x8_t pa = vfmaq_f16(vmulq_f16(ar, ar), ai, ai), pb = vfmaq_f16(vmulq_f16(br, br), bi, bi);
      a2 = vaddq_f16(a2, pa), a4 = vfmaq_f16(a4, pa, pa);
      b2 = vaddq_f16(b2, pb), b4 = vfmaq_f16(b4, pb, pb);
      cr = vfmaq_f16(vfmaq_f16(cr, ar, br), ai, bi);
      ci = vfmsq_f16(vfmaq_f16(ci, ai, br), ar, bi);
    }
    const float16x8_t u[6] = {a2, a4, b2, b4, cr, ci};
    for (int k = 0; k < 6; k++) t[k] = vaddq_f32(t[k], vaddq_f32(vcvt_f32_f16(vget_low_f16(u[k])), vcvt_high_f32_f16(u[k])));
  }
  Sums6 out;
  for (int k = 0; k < 6; k++) out.v[k] = vaddvq_f32(t[k]);
  return out;
}

// The block combined: r + j i = a y_a + (br + j bi) y_b, the weights w0 + (i + 1) dw at sample i.
KP_HALF_CODE inline void weigh_half(const uint16_t (*__restrict y)[Combiner::kBlock], size_t n, const float w0[3],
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
