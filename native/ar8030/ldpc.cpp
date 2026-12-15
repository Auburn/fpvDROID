// SPDX-License-Identifier: GPL-2.0-or-later
#include "ldpc.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>

namespace ar8030 {
namespace {

// IEEE 802.16e, rate 1/2: each entry a 96 x 96 identity shifted that far, -1 nothing.
constexpr int8_t kBase[Code::kRows][Code::kCols] = {
    {-1, 94, 73, -1, -1, -1, -1, -1, 55, 83, -1, -1, 7, 0, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1},
    {-1, 27, -1, -1, -1, 22, 79, 9, -1, -1, -1, 12, -1, 0, 0, -1, -1, -1, -1, -1, -1, -1, -1, -1},
    {-1, -1, -1, 24, 22, 81, -1, 33, -1, -1, -1, 0, -1, -1, 0, 0, -1, -1, -1, -1, -1, -1, -1, -1},
    {61, -1, 47, -1, -1, -1, -1, -1, 65, 25, -1, -1, -1, -1, -1, 0, 0, -1, -1, -1, -1, -1, -1, -1},
    {-1, -1, 39, -1, -1, -1, 84, -1, -1, 41, 72, -1, -1, -1, -1, -1, 0, 0, -1, -1, -1, -1, -1, -1},
    {-1, -1, -1, -1, 46, 40, -1, 82, -1, -1, -1, 79, 0, -1, -1, -1, -1, 0, 0, -1, -1, -1, -1, -1},
    {-1, -1, 95, 53, -1, -1, -1, -1, -1, 14, 18, -1, -1, -1, -1, -1, -1, -1, 0, 0, -1, -1, -1, -1},
    {-1, 11, 73, -1, -1, -1, 2, -1, -1, 47, -1, -1, -1, -1, -1, -1, -1, -1, -1, 0, 0, -1, -1, -1},
    {12, -1, -1, -1, 83, 24, -1, 43, -1, -1, -1, 51, -1, -1, -1, -1, -1, -1, -1, -1, 0, 0, -1, -1},
    {-1, -1, -1, -1, -1, 94, -1, 59, -1, -1, 70, 72, -1, -1, -1, -1, -1, -1, -1, -1, -1, 0, 0, -1},
    {-1, -1, 7, 65, -1, -1, -1, -1, 39, 49, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 0, 0},
    {43, -1, -1, -1, -1, 66, -1, 41, -1, -1, -1, 26, 7, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 0}};
constexpr int kDegree = 7;       // the most ones in a row
constexpr int kLearn = 24;       // blocks heard before anything is corrected
constexpr int kHopeless = 230;   // checks off past which a codeword is noise
constexpr int kTurns = 12;
constexpr int kZ = Code::kZ;

// out[i] = in[(i + shift) % 96], and back
inline void take(const int16_t *in, int shift, int16_t *out) {
  std::memcpy(out, in + shift, size_t(kZ - shift) * 2);
  std::memcpy(out + kZ - shift, in, size_t(shift) * 2);
}
inline void give(const int16_t *in, int shift, int16_t *out) {
  std::memcpy(out + shift, in, size_t(kZ - shift) * 2);
  std::memcpy(out, in + kZ - shift, size_t(shift) * 2);
}

}  // namespace

Code::Code() : _votes(2 * kMost * kChecks) {
  for (int r = 0; r < kRows; r++)
    for (int c = 0; c < kCols; c++)
      if (kBase[r][c] >= 0) _rows[r].push_back({uint16_t(c * kZ), uint16_t(kBase[r][c])});
}

bool Code::load(const std::string &path) {
  std::FILE *f = std::fopen(path.c_str(), "rb");
  if (!f) return false;
  char magic[8];
  std::vector<uint16_t> map(size_t(kMost) * kN);
  const bool named = std::fread(magic, 1, 8, f) == 8 && !std::memcmp(magic, "AR8030C1", 8);
  const size_t got = std::fread(map.data(), 2, map.size(), f);
  std::fclose(f);
  const bool ok = named && got && got % kN == 0;
  if (ok) map.resize(got), _map = std::move(map), _words = int(got / kN);
  return ok;
}

namespace {
struct Timed {
  std::chrono::steady_clock::time_point t = std::chrono::steady_clock::now();
  std::atomic<uint64_t> &spent, &calls, &worst;
  ~Timed() {
    const uint64_t us = uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t).count());
    spent += us, calls++;
    uint64_t w = worst.load(std::memory_order_relaxed);
    while (us > w && !worst.compare_exchange_weak(w, us, std::memory_order_relaxed)) {
    }
  }
};
}  // namespace

int Code::correct(int block, const int8_t *soft, uint8_t *bits, int *fixed) {
  const Timed timed{std::chrono::steady_clock::now(), _spent_us, _calls, _worst_us};
  if (fixed) *fixed = 0;
  if (_map.empty()) return -1;
  const bool learned = _seen[block].fetch_add(1, std::memory_order_relaxed) >= kLearn;
  int left = 0;
  for (int w = 0; w < _words; w++) {
    const uint16_t *map = &_map[size_t(w) * kN];
    uint8_t was[kN];
    for (int i = 0; i < kN; i++) was[i] = bits[map[i] >> 3] >> (7 - (map[i] & 7)) & 1;
    // the checks of the bits as received, and what each ought to come to
    uint8_t target[kRows][kZ];
    std::atomic<int8_t> *votes = &_votes[size_t(block * kMost + w) * kChecks];
    int off = 0;
    for (int r = 0; r < kRows; r++) {
      uint8_t sum[kZ] = {};
      for (const Edge &e : _rows[r]) {
        const uint8_t *col = was + e.col;
        for (int i = 0; i < kZ - e.shift; i++) sum[i] ^= col[i + e.shift];
        for (int i = kZ - e.shift; i < kZ; i++) sum[i] ^= col[i + e.shift - kZ];
      }
      for (int i = 0; i < kZ; i++) {
        std::atomic<int8_t> &v = votes[r * kZ + i];
        const int had = v.load(std::memory_order_relaxed);
        target[r][i] = had > 0;
        off += sum[i] != target[r][i];
        v.store(int8_t(std::clamp(had + (sum[i] ? 1 : -1), -48, 48)), std::memory_order_relaxed);
      }
    }
    if (!learned || !off) continue;
    if (off > kHopeless) {
      left++;
      continue;
    }
    // Layered normalised min-sum, a row of 96 checks at once. Here a positive value means 0.
    int16_t llr[kN];
    for (int i = 0; i < kN; i++) llr[i] = int16_t(-soft[map[i]]);
    int16_t said[kRows][kDegree][kZ] = {};
    bool good = false;
    for (int turn = 0; turn < kTurns && !good; turn++) {
      for (int r = 0; r < kRows; r++) {
        const int n = int(_rows[r].size());
        int16_t in[kDegree][kZ], least[kZ], next[kZ], odd[kZ];
        for (int i = 0; i < kZ; i++) least[i] = next[i] = 32000, odd[i] = target[r][i] ? -1 : 0;
        for (int j = 0; j < n; j++) {
          take(llr + _rows[r][j].col, _rows[r][j].shift, in[j]);
          for (int i = 0; i < kZ; i++) {
            const int16_t t = int16_t(std::clamp(in[j][i] - said[r][j][i], -4000, 4000));
            in[j][i] = t;
            const int16_t a = int16_t(t < 0 ? -t : t);
            next[i] = std::min(next[i], std::max(least[i], a));
            least[i] = std::min(least[i], a);
            odd[i] = int16_t(odd[i] ^ (t < 0 ? -1 : 0));
          }
        }
        for (int j = 0; j < n; j++) {
          int16_t out[kZ];
          for (int i = 0; i < kZ; i++) {
            const int16_t t = in[j][i];
            const int16_t a = int16_t(t < 0 ? -t : t);
            int16_t m = a == least[i] ? next[i] : least[i];
            m = int16_t(m - (m >> 2));
            const int16_t neg = int16_t(odd[i] ^ (t < 0 ? -1 : 0));
            said[r][j][i] = int16_t((m ^ neg) - neg);
            out[i] = int16_t(t + said[r][j][i]);
          }
          give(out, _rows[r][j].shift, llr + _rows[r][j].col);
        }
      }
      good = true;
      for (int r = 0; r < kRows && good; r++) {
        uint8_t sum[kZ];
        std::memcpy(sum, target[r], kZ);
        for (const Edge &e : _rows[r]) {
          const int16_t *col = llr + e.col;
          for (int i = 0; i < kZ - e.shift; i++) sum[i] ^= col[i + e.shift] < 0;
          for (int i = kZ - e.shift; i < kZ; i++) sum[i] ^= col[i + e.shift - kZ] < 0;
        }
        for (int i = 0; i < kZ; i++) good &= !sum[i];
      }
    }
    if (!good) {
      left++;
      continue;
    }
    for (int i = 0; i < kN; i++)
      if (uint8_t(llr[i] < 0) != was[i]) {
        bits[map[i] >> 3] ^= uint8_t(0x80 >> (map[i] & 7));
        if (fixed) (*fixed)++;
      }
  }
  return learned ? left : -1;
}

}  // namespace ar8030
