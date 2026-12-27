// SPDX-License-Identifier: GPL-2.0-or-later
//
// The AR8030's error-correcting code: the LDPC codes of IEEE 802.16e, n = 2304 (z = 96), at rates 1/2, 2/3 A and 3/4 B.
//
#pragma once
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ar8030 {

class Code {
public:
  static constexpr int kZ = 96, kRows = 12, kCols = 24, kN = kCols * kZ, kChecks = kRows * kZ;

  // Microseconds spent in solve(), over all threads, and calls made, since the start (for finding where the time goes).
  static uint64_t spent_us() { return _spent_us.load(std::memory_order_relaxed); }
  static uint64_t calls() { return _calls.load(std::memory_order_relaxed); }
  static uint64_t worst_us() { return _worst_us.exchange(0); }

  static constexpr int kDegree = 15;  // the most ones in a row, at any rate
  struct Edge {
    uint16_t col;   // the column's first bit
    uint16_t shift;
  };
  using Rows = std::vector<std::vector<Edge>>;
  enum class Rate { Half, TwoThirds, ThreeQuarters };  // the standard's 1/2, 2/3 A and 3/4 B
  // The base matrix's rows; negated: every shift the other way round, as a 20 MHz link has it.
  static Rows base(bool negated) { return base(Rate::Half, negated); }
  static Rows base(Rate rate, bool negated = false);
  // Layered min-sum on one codeword. llr: positive means 0, changed to what was decided. True: every check comes to
  // its target (none given: to zero).
  static bool solve(const Rows &rows, int16_t *llr, const uint8_t (*target)[kZ], int turns, int *used = nullptr);
  // How many of the checks do not come to zero; known: of how many, those with a place of no value (0) left out.
  static int failing(const Rows &rows, const int16_t *llr, int &known);
  // The parity bits of a codeword's data bits (a byte a bit).
  static std::vector<uint8_t> parity(const Rows &rows, const std::vector<uint8_t> &data);

private:
  static inline std::atomic<uint64_t> _spent_us{0}, _calls{0}, _worst_us{0};
};

}  // namespace ar8030
