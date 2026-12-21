// fpvDROID front end: 16-bit floats (IEEE half precision, eight to a NEON register) for the 40 MS/s mixer and
// halfband (demod.cpp) and the channel filter (channel_filter.cpp), on an arm64 core that has ARMv8.2's FP16
// arithmetic (FrontEnd::has_half, video.h). As HDZero's resampler (hdz/resample.cpp). The values are kept as their
// bits (uint16_t), so that the arrays of them can be members on any machine; only arm64 builds the code that uses
// them. The samples are the ADC's 12-bit steps (2048 at full scale; the combiner's weights add up to 1), each kept to
// 1 part in 2048: the largest of the sums made of them (the channel filter adds two of the halfband's outputs before
// it multiplies) stays more than ten times under the 65504 a 16-bit float holds.
#pragma once

#include <cstdint>
#include <cstring>

#if defined(__aarch64__)
#include <arm_neon.h>

namespace kp::half {

// Functions that use the FP16 instructions are compiled for cores that have them, and only such a core runs them.
#define KP_HALF_CODE __attribute__((target("arch=armv8.2-a+fp16")))
#define KP_HALF_INLINE KP_HALF_CODE inline __attribute__((always_inline))

KP_HALF_INLINE float16x8_t load8h(const uint16_t *p) { return vreinterpretq_f16_u16(vld1q_u16(p)); }
KP_HALF_INLINE void store8h(uint16_t *p, float16x8_t v) { vst1q_u16(p, vreinterpretq_u16_f16(v)); }
KP_HALF_INLINE float16x8_t dup8h(float v) { return vdupq_n_f16(static_cast<float16_t>(v)); }
KP_HALF_INLINE float16x8_t dup8h_bits(uint16_t b) { return vreinterpretq_f16_u16(vdupq_n_u16(b)); }
// eight 32-bit floats at p as 16-bit, and back (to the nearest)
KP_HALF_INLINE float16x8_t load8f(const float *p) {
  return vcvt_high_f16_f32(vcvt_f16_f32(vld1q_f32(p)), vld1q_f32(p + 4));
}
KP_HALF_INLINE void store8f(float *p, float16x8_t v) {
  vst1q_f32(p, vcvt_f32_f16(vget_low_f16(v)));
  vst1q_f32(p + 4, vcvt_high_f32_f16(v));
}
// n 16-bit floats at h as 32-bit at f, and on to the next multiple of 8 (both arrays have the room)
KP_HALF_CODE inline void to_floats(const uint16_t *__restrict h, int n, float *__restrict f) {
  for (int i = 0; i < n; i += 8) store8f(f + i, load8h(h + i));
}
// a 32-bit float as a 16-bit float's bits (to the nearest: fcvt, which every arm64 core has)
inline uint16_t to16(float v) {
  const __fp16 h = v;
  uint16_t u;
  std::memcpy(&u, &h, sizeof u);
  return u;
}

}  // namespace kp::half
#endif
