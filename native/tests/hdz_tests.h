// What HDZero's test programs share (hdz_tests.cpp, hdz_blocks_tests.cpp, hdz_samples_tests.cpp and others): plain checks,
// as in radio_tests.cpp, and what a transmitter has sent, to hold the decoder's frames against.
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "arithmetic.h"
#include "frontend.h"
#include "hdz_tx.h"

using namespace kp;
using hdz::Arithmetic;

inline int g_checks = 0, g_failed = 0;
inline bool g_verbose = false;
#define CHECK(c)                                                                  \
  do {                                                                            \
    g_checks++;                                                                   \
    if (!(c)) {                                                                   \
      g_failed++;                                                                 \
      std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c);  \
    }                                                                             \
  } while (0)

inline bool no_half() {  // (an arm64 core before ARMv8.2)
  if (!hdz::has_half()) std::printf("this machine has no 16-bit floats: Half is not tested\n");
  return !hdz::has_half();
}

// What a transmitter has sent, to hold the decoder's frames against: each frame's cells, made as the decoder gets
// that far.
struct Sent {
  const hdztx::Transmitter &tx;
  std::vector<std::vector<uint8_t>> frames = {};
  // A decoded frame's cells (of its mode's stream; their stream bits, hdz::kCellBits) against the frames sent: the
  // share equal to the sent frame it is nearest, and which that is (-1: none sent yet), and the most of them in the
  // right quadrant (their sign bits).
  struct Match {
    double equal = 0, quadrant = 0;
    int frame = -1;
  };
  Match nearest(const uint8_t *cells, size_t n, const hdz::Mode &mode) {
    while (int(frames.size()) < tx.frames_begun()) frames.push_back(tx.cells_of(int(frames.size())));
    Match best;
    for (size_t f = frames.size(); f-- > 0 && best.equal < 1;) {  // (from the newest: a clean frame is one of those)
      const auto &s = frames[f];
      size_t eq = 0, eq_q = 0;
      for (size_t i = 0; i < n && i < s.size(); i++) eq += (cells[i] & hdz::kCellBits) == s[i], eq_q += ((cells[i] ^ s[i]) & 3) == 0;
      if (double(eq) / double(mode.stream()) > best.equal) best.equal = double(eq) / double(mode.stream()), best.frame = int(f);
      best.quadrant = std::max(best.quadrant, double(eq_q) / double(mode.stream()));
    }
    return best;
  }
};
