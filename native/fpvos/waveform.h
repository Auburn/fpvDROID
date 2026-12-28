// SPDX-License-Identifier: GPL-2.0-or-later
//
// The signal of a reply, made from its 3024 bits: what the frame maker imitates (reply_make.h). At 5.6 MS/s: a preamble
// of 512 samples, two training symbols without a prefix between them, then 14 symbols of 544 (512 and a prefix of 32),
// on the tones -108..-1 and 1..108. Every tone carries one bit as +1 or -1, turned over by a fixed sequence. MEASURED on
// recorded replies (correlation 0.95 over the data).
#pragma once
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <initializer_list>
#include <vector>

#include "waveform_tables.h"

namespace kp::wave {

using cd = std::complex<double>;
constexpr int kSymbols = 14, kTones = 216, kBits = kSymbols * kTones;
constexpr size_t kSamples = 9996;
constexpr double kStart = 303.279;  // where the preamble begins

// A reply's bits are XORed with this before the code's parity is made of them: s[n] = s[n-14] ^ s[n-15].
inline std::vector<uint8_t> white(size_t n) {
  std::vector<uint8_t> s = {0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 0, 1, 1};
  while (s.size() < n) s.push_back(uint8_t(s[s.size() - 14] ^ s[s.size() - 15]));
  s.resize(n);
  return s;
}

// The tone's number (-108..108, none at 0) of a symbol's t-th bit, and its subcarrier (the pilots' rule counts these).
inline int tone_of(int t) { return t < 108 ? t - 108 : t - 107; }
inline bool pilot(int symbol, int t) { return (t + (t >= 108)) % 9 == 8 - 3 * (symbol % 3); }

namespace detail {
// An x^11 register, beginning 1, 0, 0, ...
inline std::array<uint8_t, 2047> run(std::initializer_list<int> back) {
  std::array<uint8_t, 2047> s{};
  s[0] = 1;
  for (int n = 11; n < 2047; n++)
    for (int b : back) s[size_t(n)] ^= s[size_t(n - b)];
  return s;
}
}  // namespace detail

// What turns over the data tone of subcarrier `c` in data symbol `symbol`.
inline int sign_of(int symbol, int c) {
  static const std::array<uint8_t, 2047> q = detail::run({2, 11});
  static const int shift = [] {
    static constexpr uint8_t kBegins[11] = {0, 0, 0, 1, 0, 1, 1, 1, 0, 0, 0};
    for (int k = 0; k < 2047; k++) {
      int i = 0;
      while (i < 11 && q[size_t((k + i) % 2047)] == kBegins[i]) i++;
      if (i == 11) return k;
    }
    return 0;
  }();
  return q[size_t((shift + 218 + c - symbol + 2047) % 2047)];
}

// The two training symbols' 216 bits: a Gold sequence which the air unit's address chooses, by the XOR of its four bytes
// (`id`). An air unit hears replies only with its own.
inline std::array<uint8_t, kTones> training_bits(int id) {
  static const std::array<uint8_t, 2047> x1 = detail::run({3, 6, 9, 11}), x2 = detail::run({9, 11});
  std::array<uint8_t, kTones> g{};
  for (int i = 0; i < kTones; i++) {
    const int c = kTones + i;
    g[size_t(i)] = uint8_t(x1[size_t((1627 - id + c) % 2047)] ^ x2[size_t((1627 + c) % 2047)]);
  }
  return g;
}

// The reply with these bits (kBits of them, pilots 0), for the air unit of training id `id`.
inline std::vector<cd> signal(const std::vector<uint8_t> &bits, int id) {
  std::vector<cd> y(kSamples, cd(0, 0));
  std::array<cd, 512> circle;
  constexpr double kTurn = 6.283185307179586476925 / 512;
  for (int i = 0; i < 512; i++) circle[size_t(i)] = cd(std::cos(kTurn * i), std::sin(kTurn * i));
  // a tone over [from, from + length): value * e^(2 pi i k (n - origin) / 512)
  const auto tone = [&](double from, int length, int k, cd value, double origin) {
    const cd v = value * std::polar(1.0, -kTurn * k * origin);
    const int end = int(std::ceil(from + length)), step = (k % 512 + 512) % 512;
    int n = int(std::ceil(from)), at = int((long(n) * step) % 512);
    for (; n < end; n++, at = (at + step) & 511) y[size_t(n)] += v * circle[size_t(at)];
  };
  for (int q = -28; q <= 28; q++)
    tone(kStart, 512, 4 * q, cd(kPreamble[q + 28][0], kPreamble[q + 28][1]), kStart);
  const auto g = training_bits(id);
  for (int t = 0; t < kTones; t++) tone(kStart + 512, 1024, tone_of(t), cd(g[size_t(t)] ? -1 : 1, 0), kStart + 512);
  for (int s = 0; s < kSymbols; s++) {
    const double a = kStart + 1536 + 544 * s;
    for (int t = 0; t < kTones; t++) {
      const int bit = bits[size_t(s * kTones + t)] ^ sign_of(s, t + (t >= 108));
      tone(a, 544, tone_of(t), cd(bit ? -1 : 1, 0), a + 32);
    }
  }
  return y;
}

}  // namespace kp::wave
