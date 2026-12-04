// fpvDROID decoder: four floats at a time (or two), by the compilers' own vector type (GCC and Clang: SSE on a PC,
// NEON on a phone, wasm SIMD on the web alike; no intrinsics). For the loops the compilers do not make vectors of
// themselves: filters that feed back (biquad.h), and filters whose taps they would not run across outputs. The
// loads and stores are from kepyur (gilankpam/kepyur 3c9f51d, its dsp/vec.h).
#pragma once

namespace kp {

typedef float v4f __attribute__((vector_size(16)));
typedef float v2f __attribute__((vector_size(8)));

inline v4f load4(const float *p) {
  v4f v;
  __builtin_memcpy(&v, p, sizeof v);
  return v;
}
inline void store4(float *p, v4f v) { __builtin_memcpy(p, &v, sizeof v); }

}  // namespace kp
