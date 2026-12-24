// What the combiner's test programs share (kp_combiner_tests: combiner_tests.cpp, kp_antenna_weights_tests:
// antenna_weights_tests.cpp): plain checks, as in radio_tests.cpp, and two antennas' samples through a combiner.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <vector>

#include "bank_paths.h"
#include "combine.h"
#include "half.h"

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

// Sample i of a stream of either kind.
inline cf sample_of(const IqBlock &x, size_t i) {
#if defined(__aarch64__)
  if (x.half) return cf(half::to32(x.r[i]), half::to32(x.i[i]));
#endif
  return x.iq[i];
}

// The banks of t through the combiner, as the radio hands them over (8192 samples, ~205 us at 40 MS/s), and what
// came out: laid out, or on a core that combines in 16-bit floats, in those from a bank's words. Each process() gives the
// measurement one slice, and 64 slices make a verdict: 64 banks are one measurement.
constexpr size_t kBank = 8192, kVerdict = 64 * kBank;

inline std::vector<cf> feed(Combiner &c, const TwoPaths &t, size_t from = 0, size_t to = SIZE_MAX) {
  std::vector<cf> out;
  std::vector<cf> a(kBank);
  std::vector<uint64_t> words(kBank);
  IqBlock x;
  for (size_t at = from; at + kBank <= std::min(to, t.a.size()); at += kBank) {
    if (half::cpu_has_fp16()) {
      for (size_t i = 0; i < kBank; i++) words[i] = word_of(t.a[at + i], t.b[at + i]);
      c.process(reinterpret_cast<const uint8_t *>(words.data()), kBank, true, x);
      for (size_t i = 0; i < kBank; i++) out.push_back(sample_of(x, i));
      continue;
    }
    std::copy(t.a.begin() + at, t.a.begin() + at + kBank, a.begin());
    c.process(a.data(), t.b.data() + at, kBank);
    out.insert(out.end(), a.begin(), a.end());
  }
  return out;
}
