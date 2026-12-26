// fpvDROID decoder: four floats at a time (or two), by the compilers' own vector type (GCC and Clang: SSE on a PC,
// NEON on a phone, wasm SIMD on the web alike; no intrinsics). For the loops the compilers do not make vectors of
// themselves: filters that feed back (biquad.h), filters whose taps they would not run across outputs (even_fir.cpp),
// and passes over a line or a block (line_separator.cpp, line_draw.cpp, dc_restore.cpp, combine.cpp).
#pragma once
#include <cstddef>

namespace kp {

typedef float v4f __attribute__((vector_size(16)));
typedef float v2f __attribute__((vector_size(8)));

// Four floats at p as a vector, and back (anywhere: p need not be aligned).
inline v4f load4(const float *p) {
  v4f v;
  __builtin_memcpy(&v, p, sizeof v);
  return v;
}
inline void store4(float *p, v4f v) { __builtin_memcpy(p, &v, sizeof v); }
// A vector of one value.
inline v4f all4(float x) { return v4f{x, x, x, x}; }

// N vectors side by side: an std::array of them, but that each lies where a vector has to. Microsoft's library packs what
// its array, pair and optional hold to 8 bytes, and a vector at such a place, read or written through a pointer or a
// reference, ends the program there. So no vector is kept in one of those.
template <typename V, size_t N> struct alignas(V) Vectors {
  V v[N];
  V &operator[](size_t i) { return v[i]; }
  const V &operator[](size_t i) const { return v[i]; }
  V *data() { return v; }
};
static_assert(alignof(Vectors<v4f, 3>) == sizeof(v4f) && sizeof(Vectors<v4f, 3>) == 3 * sizeof(v4f));

}  // namespace kp
