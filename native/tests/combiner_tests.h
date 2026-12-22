// What the combiner's test programs share (kp_combiner_tests: combiner_tests.cpp, kp_antenna_weights_tests:
// antenna_weights_tests.cpp): plain checks, as in radio_tests.cpp, and two antennas' samples through a combiner.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <vector>

#include "combine.h"

using namespace kp;

inline int g_checks = 0, g_failed = 0;
#define CHECK(c)                                                                  \
  do {                                                                            \
    g_checks++;                                                                   \
    if (!(c)) {                                                                   \
      g_failed++;                                                                 \
      std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c);  \
    }                                                                             \
  } while (0)

// Two antennas' samples of one transmitter; the size of something at sample i (a carrier, a noise).
struct TwoPaths {
  std::vector<cf> a, b;
};
using Amp = std::function<float(size_t)>;

// The banks of t through the combiner, as the radio hands them over (8192 samples, ~205 us at 40 MS/s), and what
// came out. Each process() gives the measurement one slice, and 64 slices make a verdict: 64 banks are one
// measurement.
constexpr size_t kBank = 8192, kVerdict = 64 * kBank;

inline std::vector<cf> feed(Combiner &c, const TwoPaths &t, size_t from = 0, size_t to = SIZE_MAX) {
  std::vector<cf> out;
  std::vector<cf> a(kBank);
  for (size_t at = from; at + kBank <= std::min(to, t.a.size()); at += kBank) {
    std::copy(t.a.begin() + at, t.a.begin() + at + kBank, a.begin());
    c.process(a.data(), t.b.data() + at, kBank);
    out.insert(out.end(), a.begin(), a.end());
  }
  return out;
}
