// The training symbol of a reply, made for the air unit it is said to.
//
// A reply's two training symbols carry 216 bits of a Gold sequence which the air unit's address chooses; an air unit
// hears replies only with its own. The recorded carrier burst has that of the unit it was recorded with. This finds which
// that is and writes the wanted one into the carrier, so burst_of() and everything after it stay as they are.
#pragma once
#include "reply_make.h"

#include <array>

namespace kp::reply {

// The XOR of the address's four bytes: all that the sequence depends on.
inline int training_id(const packet::Identity &air) { return air[0] ^ air[1] ^ air[2] ^ air[3]; }

// The reply's 216 training bits (bits 216..431 of the sequence), in the order of Tables::tones.
inline std::array<uint8_t, 216> training_bits(int id) {
  // Two x^11 registers, each beginning 1, 0, 0, ...
  const auto run = [](std::initializer_list<int> back) {
    std::array<uint8_t, 2047> s{};
    s[0] = 1;
    for (int n = 11; n < 2047; n++)
      for (int b : back) s[size_t(n)] ^= s[size_t(n - b)];
    return s;
  };
  const auto x1 = run({3, 6, 9, 11}), x2 = run({9, 11});
  std::array<uint8_t, 216> g{};
  for (int i = 0; i < 216; i++) {
    const int c = 216 + i;
    g[size_t(i)] = uint8_t(x1[size_t((1627 - id + c) % 2047)] ^ x2[size_t((1627 + c) % 2047)]);
  }
  return g;
}

// Makes T.carrier's training symbols those of `air`. May be called again for another unit. False: the carrier's own
// could not be read (nothing is changed then). `was`, if given: the id the carrier had.
inline bool set_training(Tables &T, const packet::Identity &air, int *was = nullptr) {
  constexpr int N = 512, kEarly = 6;  // (the transform begins this much before the symbol, as for the data symbols)
  if (T.tones.size() != 216 || T.carrier.empty()) return false;
  const int L = int(T.meta.at("L")), start = int(T.meta.at("start"));
  const double cfo = T.meta.at("cfo"), FS = T.meta.at("FS"), fc = T.meta.at("fc");
  const long p = long(T.meta.at("p"));
  const long first = long(start) + 2 * L - 2 * N;  // two symbols without a prefix between them, before the data
  if (first < kEarly) return false;

  cd mean(0, 0);
  for (const auto &v : T.carrier) mean += cd(v.real(), v.imag());
  mean /= double(T.carrier.size());
  const auto mix = [&](size_t i) {
    const double a = 2 * kPi * fc * double(p + long(i)) / 20e6;
    return cd(std::cos(a), std::sin(a));
  };
  std::vector<cd> x(T.carrier.size());
  for (size_t i = 0; i < x.size(); i++) x[i] = (cd(T.carrier[i].real(), T.carrier[i].imag()) - mean) * std::conj(mix(i));
  std::vector<cd> y = resample_poly(x, 7, 25);
  if (long(y.size()) < first + 2 * N) return false;
  for (size_t n = 0; n < y.size(); n++) {
    const double a = -2 * kPi * cfo * double(n) / FS;
    y[n] *= cd(std::cos(a), std::sin(a));
  }

  // What each tone carries, from the second copy: an early window on the first would take in the preamble before it.
  std::array<cd, 216> X;
  for (int j = 0; j < 216; j++) {
    cd sum(0, 0);
    for (int m = 0; m < N; m++) {
      const double a = -2 * kPi * double((int(T.tones[size_t(j)]) * m) % N) / N;
      sum += y[size_t(first - kEarly + N + m)] * cd(std::cos(a), std::sin(a));
    }
    X[size_t(j)] = sum;
  }

  // The channel is nearly the same on neighbouring tones but for a turn per tone, so each pair says whether their bits
  // differ. The turn is taken out first (what it leaves real, up to a sign that the search does not care about).
  std::vector<std::pair<int, cd>> q;
  cd twice(0, 0);
  for (int j = 0; j + 1 < 216; j++) {
    if (T.tones[size_t(j + 1)] - T.tones[size_t(j)] != 1) continue;
    const cd v = X[size_t(j + 1)] * std::conj(X[size_t(j)]);
    q.emplace_back(j, v);
    if (std::abs(v) > 0) twice += (v / std::abs(v)) * (v / std::abs(v));
  }
  const double turn = std::arg(twice) / 2;
  const cd back(std::cos(turn), -std::sin(turn));
  int old = -1, fewest = 1 << 30, second = 1 << 30;
  for (int id = 0; id < 256; id++) {
    const auto g = training_bits(id);
    int wrong = 0;
    for (const auto &[j, v] : q) wrong += int(g[size_t(j)] != g[size_t(j + 1)]) != int((v * back).real() < 0);
    wrong = std::min(wrong, int(q.size()) - wrong);
    if (wrong < fewest) second = fewest, fewest = wrong, old = id;
    else if (wrong < second) second = wrong;
  }
  if (old < 0 || fewest > int(q.size()) / 10 || second < int(q.size()) / 4) return false;
  if (was) *was = old;
  const int wanted = training_id(air);
  if (wanted == old) return true;

  // turn round the tones whose bits differ
  const auto have = training_bits(old), want = training_bits(wanted);
  std::vector<cd> delta(size_t(T.meta.at("leny")), cd(0, 0));
  for (int m = 0; m < 2 * N; m++) {
    const size_t n = size_t(first + m);
    if (n >= delta.size()) break;
    cd sum(0, 0);
    for (int j = 0; j < 216; j++) {
      if (have[size_t(j)] == want[size_t(j)]) continue;
      const double a = 2 * kPi * double((int(T.tones[size_t(j)]) * (m + kEarly)) % N) / N;
      sum += X[size_t(j)] * cd(std::cos(a), std::sin(a));
    }
    const double a = 2 * kPi * cfo * double(n) / FS;
    delta[n] = sum * (-2.0 / N) * cd(std::cos(a), std::sin(a));
  }
  std::vector<cd> up = resample_poly(delta, 25, 7);
  up.resize(T.carrier.size(), cd(0, 0));
  for (size_t i = 0; i < T.carrier.size(); i++) {
    const cd v = up[i] * mix(i);
    T.carrier[i] += std::complex<float>(float(v.real()), float(v.imag()));
  }
  return true;
}

}  // namespace kp::reply
