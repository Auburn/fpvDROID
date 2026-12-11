// What HDZero's two test programs share (kp_hdz_tests: hdz_tests.cpp, kp_hdz_hide_tests: hdz_hide_tests.cpp): plain
// checks, as in radio_tests.cpp, and what a transmitter has sent, to hold the decoder's frames against.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "frontend.h"
#include "hdz_tx.h"

using namespace kp;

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

// What a transmitter has sent, to hold the decoder's frames against: each frame's cells, made as the decoder gets
// that far.
struct Sent {
  const hdztx::Transmitter &tx;
  std::vector<std::vector<uint8_t>> frames = {};
  // The share of a decoded frame's cells (of its mode's stream) equal to the sent frame it is nearest (their stream
  // bits: hdz::kCellBits), and which that is.
  double nearest(const uint8_t *cells, size_t n, const hdz::Mode &mode, int *which = nullptr) {
    while (int(frames.size()) < tx.frames_begun()) frames.push_back(tx.cells_of(int(frames.size())));
    double best = 0;
    for (size_t f = 0; f < frames.size(); f++) {
      const auto &s = frames[f];
      size_t eq = 0;
      for (size_t i = 0; i < n && i < s.size(); i++) eq += (cells[i] & hdz::kCellBits) == s[i];
      if (double(eq) / double(mode.stream()) > best) {
        best = double(eq) / double(mode.stream());
        if (which) *which = int(f);
      }
    }
    return best;
  }
};
