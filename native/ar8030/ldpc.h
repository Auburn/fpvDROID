// SPDX-License-Identifier: GPL-2.0-or-later
//
// The AR8030's error-correcting code at its rate 1/2 steps: the LDPC code of IEEE 802.16e, n = 2304 (z = 96). Codewords
// to a block: sixteen on a 10 MHz link at MCS 6, eight at 5 MHz MCS 6, four at 5 MHz MCS 3. The raw bits as received (scrambled) meet each parity check with a fixed
// result, which is not zero and differs between links: it is learned from the signal itself, by majority.
//
// The map file (not part of fpvDROID, made from recordings): "AR8030C1"; codewords x 2304 uint16, where in its block each
// codeword's bits are (data first, then parity).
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
  static constexpr int kMost = 16, kZ = 96, kRows = 12, kCols = 24, kN = kCols * kZ, kChecks = kRows * kZ;

  Code();
  bool load(const std::string &path);

  // soft: the block's places, positive for a 1, larger for surer. bits: the same block's hard bits (first place
  // in the first byte's top bit), corrected where a codeword can be. Returns the codewords left wrong (0: all of the
  // block is right), or -1 while nothing can be said (no map, or the checks not yet learned); fixed: how many bits were
  // changed. Safe to call from several threads.
  int correct(int block, const int8_t *soft, uint8_t *bits, int *fixed = nullptr);
  // Microseconds spent in correct(), over all threads, and calls made, since the start (for finding where the time goes).
  static uint64_t spent_us() { return _spent_us.load(std::memory_order_relaxed); }
  static uint64_t calls() { return _calls.load(std::memory_order_relaxed); }
  static uint64_t worst_us() { return _worst_us.exchange(0); }

private:
  static inline std::atomic<uint64_t> _spent_us{0}, _calls{0}, _worst_us{0};
  struct Edge {
    uint16_t col;   // the column's first bit
    uint16_t shift;
  };
  std::array<std::vector<Edge>, kRows> _rows;
  std::vector<uint16_t> _map;
  int _words = 0;
  std::vector<std::atomic<int8_t>> _votes;  // 2 blocks x words x checks
  std::atomic<unsigned> _seen[2] = {};
};

}  // namespace ar8030
