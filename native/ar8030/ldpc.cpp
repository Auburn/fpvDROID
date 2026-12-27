// SPDX-License-Identifier: GPL-2.0-or-later
#include "ldpc.h"

#include <algorithm>
#include <chrono>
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
// The same standard's rate 2/3 A and 3/4 B.
constexpr int8_t kBase23[8][Code::kCols] = {
    {3, 0, -1, -1, 2, 0, -1, 3, 7, -1, 1, 1, -1, -1, -1, -1, 1, 0, -1, -1, -1, -1, -1, -1},
    {-1, -1, 1, -1, 36, -1, -1, 34, 10, -1, -1, 18, 2, -1, 3, 0, -1, 0, 0, -1, -1, -1, -1, -1},
    {-1, -1, 12, 2, -1, 15, -1, 40, -1, 3, -1, 15, -1, 2, 13, -1, -1, -1, 0, 0, -1, -1, -1, -1},
    {-1, -1, 19, 24, -1, 3, 0, -1, 6, -1, 17, -1, -1, -1, 8, 39, -1, -1, -1, 0, 0, -1, -1, -1},
    {20, -1, 6, -1, -1, 10, 29, -1, -1, 28, -1, 14, -1, 38, -1, -1, 0, -1, -1, -1, 0, 0, -1, -1},
    {-1, -1, 10, -1, 28, 20, -1, -1, 8, -1, 36, -1, 9, -1, 21, 45, -1, -1, -1, -1, -1, 0, 0, -1},
    {35, 25, -1, 37, -1, 21, -1, -1, 5, -1, -1, 0, -1, 4, 20, -1, -1, -1, -1, -1, -1, -1, 0, 0},
    {-1, 6, 6, -1, -1, -1, 4, -1, 14, 30, -1, 3, 36, -1, 14, -1, 1, -1, -1, -1, -1, -1, -1, 0}};
constexpr int8_t kBase34[6][Code::kCols] = {
    {-1, 81, -1, 28, -1, -1, 14, 25, 17, -1, -1, 85, 29, 52, 78, 95, 22, 92, 0, 0, -1, -1, -1, -1},
    {42, -1, 14, 68, 32, -1, -1, -1, -1, 70, 43, 11, 36, 40, 33, 57, 38, 24, -1, 0, 0, -1, -1, -1},
    {-1, -1, 20, -1, -1, 63, 39, -1, 70, 67, -1, 38, 4, 72, 47, 29, 60, 5, 80, -1, 0, 0, -1, -1},
    {64, 2, -1, -1, 63, -1, -1, 3, 51, -1, 81, 15, 94, 9, 85, 36, 14, 19, -1, -1, -1, 0, 0, -1},
    {-1, 53, 60, 80, -1, 26, 75, -1, -1, -1, -1, 86, 77, 1, 3, 72, 60, 25, -1, -1, -1, -1, 0, 0},
    {77, -1, -1, -1, 15, 28, -1, 35, -1, 72, 30, 68, 85, 84, 26, 64, 11, 89, 0, -1, -1, -1, -1, 0}};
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

Code::Rows Code::base(Rate rate, bool negated) {
  const int8_t (*const from)[kCols] = rate == Rate::Half ? kBase : rate == Rate::TwoThirds ? kBase23 : kBase34;
  Rows rows(rate == Rate::Half ? kRows : rate == Rate::TwoThirds ? 8 : 6);
  for (size_t r = 0; r < rows.size(); r++)
    for (int c = 0; c < kCols; c++)
      if (from[r][c] >= 0) rows[r].push_back({uint16_t(c * kZ), uint16_t(negated ? (kZ - from[r][c]) % kZ : from[r][c])});
  return rows;
}

int Code::failing(const Rows &rows, const int16_t *llr, int &known) {
  int off = 0;
  known = 0;
  for (const auto &row : rows) {
    uint8_t sum[kZ] = {}, blank[kZ] = {};
    for (const Edge &e : row) {
      const int16_t *col = llr + e.col;
      for (int i = 0; i < kZ - e.shift; i++) sum[i] ^= col[i + e.shift] < 0, blank[i] |= !col[i + e.shift];
      for (int i = kZ - e.shift; i < kZ; i++) sum[i] ^= col[i + e.shift - kZ] < 0, blank[i] |= !col[i + e.shift - kZ];
    }
    for (int i = 0; i < kZ; i++) off += sum[i] & !blank[i], known += !blank[i];
  }
  return off;
}

std::vector<uint8_t> Code::parity(const Rows &rows, const std::vector<uint8_t> &data) {
  const size_t m = rows.size(), z = kZ, k = data.size();
  std::vector<uint8_t> s(m * z), p(m * z);
  for (size_t r = 0; r < m; r++)
    for (const Edge &e : rows[r])
      for (size_t i = 0; e.col < k && i < z; i++) s[r * z + i] ^= data[e.col + (i + e.shift) % z];
  // All rows together leave the first parity column alone, which has three entries: two the same, and one.
  std::vector<int> first(m, -1);
  int one = 0;
  for (size_t r = 0; r < m; r++)
    for (const Edge &e : rows[r])
      if (e.col == k) first[r] = e.shift;
  for (size_t r = 0; r < m; r++)
    if (first[r] >= 0 && std::count(first.begin(), first.end(), first[r]) % 2) one = first[r];
  for (size_t i = 0; i < z; i++)
    for (size_t r = 0; r < m; r++) p[(i + size_t(one)) % z] ^= s[r * z + i];
  // then down the staircase
  for (size_t r = 0; r + 1 < m; r++)
    for (size_t i = 0; i < z; i++)
      p[(r + 1) * z + i] = s[r * z + i] ^ (r ? p[r * z + i] : 0) ^ (first[r] >= 0 ? p[(i + size_t(first[r])) % z] : 0);
  return p;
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

bool Code::solve(const Rows &rows, int16_t *llr, const uint8_t (*target)[kZ], int turns, int *used) {
  const Timed timed{std::chrono::steady_clock::now(), _spent_us, _calls, _worst_us};
  // Layered normalised min-sum, a row of 96 checks at once. Here a positive value means 0.
  const int kRows = int(rows.size());
  static thread_local int16_t said[Code::kRows][kDegree][kZ];
  for (int r = 0; r < kRows; r++) std::memset(said[r], 0, rows[size_t(r)].size() * sizeof said[r][0]);
  bool good = false;
  for (int turn = 0; turn < turns && !good; turn++) {
    if (used) ++*used;
    for (int r = 0; r < kRows; r++) {
      const int n = int(rows[r].size());
      int16_t in[kDegree][kZ], least[kZ], next[kZ], odd[kZ];
      for (int i = 0; i < kZ; i++) least[i] = next[i] = 32000, odd[i] = target && target[r][i] ? -1 : 0;
      for (int j = 0; j < n; j++) {
        take(llr + rows[r][j].col, rows[r][j].shift, in[j]);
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
        give(out, rows[r][j].shift, llr + rows[r][j].col);
      }
    }
    good = true;
    for (int r = 0; r < kRows && good; r++) {
      uint8_t sum[kZ] = {};
      if (target) std::memcpy(sum, target[r], kZ);
      for (const Edge &e : rows[r]) {
        const int16_t *col = llr + e.col;
        for (int i = 0; i < kZ - e.shift; i++) sum[i] ^= col[i + e.shift] < 0;
        for (int i = kZ - e.shift; i < kZ; i++) sum[i] ^= col[i + e.shift - kZ] < 0;
      }
      for (int i = 0; i < kZ; i++) good &= !sum[i];
    }
  }
  return good;
}


}  // namespace ar8030
