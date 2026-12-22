// fpvDROID decoder: passes over a row of pixels, four at a time (vec.h). What the whole-line separator
// (line_separator.cpp) and the noise filter (noise_filter.cpp) write theirs with.
#pragma once
#include "vec.h"

namespace kp {

inline v4f vmin(v4f a, v4f b) { return a < b ? a : b; }
inline v4f vmax(v4f a, v4f b) { return a > b ? a : b; }
inline v4f vabs(v4f a) { return vmax(a, -a); }
// Neighbours added up: a0 + a1, a2 + a3, b0 + b1, b2 + b3.
inline v4f pairs(v4f a, v4f b) {
  return __builtin_shufflevector(a, b, 0, 2, 4, 6) + __builtin_shufflevector(a, b, 1, 3, 5, 7);
}

// p[0 .. n) with its ends held for k entries either side: p has that much room before and after it
inline void hold_ends(float *p, int n, int k) {
  const float first = p[0], last = p[n - 1];
  for (int i = 0; i < k; i++) p[-1 - i] = first, p[n + i] = last;
}

// A pass over n entries of some rows (n a multiple of 4), four at a time: get(x) works out what belongs at x ..
// x + 3 and put(x, .) stores it. Two fours a pass, both worked out before either is stored, so that the compiler
// takes them side by side (each step for the one and then for the other, their loads and stores in pairs). A
// four's steps hang on one another from its loads to its stores, and a phone's core gets through two such chains
// side by side sooner than through one and then the other: the comb's pass is 173 instructions for 8 pixels on
// arm64 so, where one four a pass is 80, and with the other passes written so the decoder takes 2 % less time on
// an LG G7.
template <typename G, typename P> inline void by_fours(int n, G get, P put) {
  int x = 0;
  for (; x + 8 <= n; x += 8) {
    const auto a = get(x), b = get(x + 4);
    put(x, a);
    put(x + 4, b);
  }
  for (; x < n; x += 4) put(x, get(x));
}

}  // namespace kp
