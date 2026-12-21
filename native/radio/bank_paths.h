// fpvDROID radio: a watched bank's 64-bit words as the samples of its two antenna paths: one path laid out as floats
// (unpack_path), or both handed to the combiner as it gets to them (BankPaths).
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>

#include "analog_gain.h"
#include "combine.h"
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace kp {

// The sample in a word's lowest 12 bits (wifi-sdr's la_i, whose header wants libusb's; the tests have neither).
inline int low12(uint64_t w) { return static_cast<int32_t>(static_cast<uint32_t>(w & 0xFFF) << 20) >> 20; }

// n of a bank's 64-bit words at p as samples of one path: its I in the 12 bits from kShift up, its Q in the next 12
// (The shift a constant: with it a variable the loop shifts every word once more.)
template <int kShift>
inline void unpack_words(const uint8_t *p, size_t n, cf *out) {
  for (size_t i = 0; i < n; i++) {
    uint64_t w;
    std::memcpy(&w, p + 8 * i, 8);
    w >>= kShift;
    out[i] = cf(static_cast<float>(low12(w)), static_cast<float>(low12(w >> 12)));
  }
}

// The same of path A (0: I [11:0], Q [23:12]) or path B (1: the same 24 bits up, kDmaBothPaths8822b).
inline void unpack_path(int path, const uint8_t *p, size_t n, cf *out) {
  if (path)
    unpack_words<24>(p, n, out);
  else
    unpack_words<0>(p, n, out);
}

// A watched bank's words as the combiner's two paths (Combiner::Paths): a stretch of a path is unpacked when the
// combiner asks for it. On the way the gain's watch has its samples of each path looked through
// (LevelReading::look): every one of them once and in the bank's order, whatever the combiner asks for twice or not
// at all (in select mode it leaves most of the path it does not use alone).
class BankPaths final : public Combiner::BothPaths {
public:
  BankPaths(const uint8_t *words, size_t ns) : _words(words), _ns(ns) {}
  void fetch(int path, size_t from, size_t n, cf *out) override {
    unpack_path(path, _words + 8 * from, n, out);
    if (from + n <= _seen[path]) return;  // (looked through before)
    look_up_to(path, from);
    const size_t next = to_look_at(_seen[path]);
    if (next < from + n) LevelReading::look(out + (next - from), from + n - next, _looked[path]);
    _seen[path] = from + n;
  }
#if defined(__aarch64__)
  // Both paths as they are in the words, eight words at a time: taken apart into their four 16-bit parts, a path's
  // 12 bits of I or of Q lie in one of those or across two, and go to the top of an integer, then down with the sign.
  void fetch(size_t from, size_t n, int16_t *ar, int16_t *ai, int16_t *br, int16_t *bi) override {
    for (size_t i = 0; i < n; i += 8) {
      const uint16x8x4_t w = vld4q_u16(reinterpret_cast<const uint16_t *>(_words + 8 * (from + i)));
      const auto put = [i](int16_t *to, uint16x8_t top) { vst1q_s16(to + i, vshrq_n_s16(vreinterpretq_s16_u16(top), 4)); };
      put(ar, vshlq_n_u16(w.val[0], 4));                               // [11:0]
      put(ai, vsliq_n_u16(vshrq_n_u16(w.val[0], 8), w.val[1], 8));     // [23:12]
      put(br, vsliq_n_u16(vshrq_n_u16(w.val[1], 4), w.val[2], 12));    // [35:24]
      put(bi, w.val[2]);                                               // [47:36]
    }
    look(kA, from, n, ar, ai);
    look(kB, from, n, br, bi);
  }
#endif
  // What the gain's watch reads of a path, once the combiner has had the bank.
  const LevelReading::Looked &looked(int path) {
    look_up_to(path, _ns);
    return _looked[path];
  }

private:
  static constexpr int kA = 0, kB = 1;
#if defined(__aarch64__)
  // The gain's watch over a path's samples from .. from + n as integers.
  void look(int path, size_t from, size_t n, const int16_t *r, const int16_t *q) {
    if (from + n <= _seen[path]) return;
    look_up_to(path, from);
    int64_t s2 = 0;
    int32_t s1r = 0, s1i = 0;
    size_t i = to_look_at(_seen[path]) - from, k = 0;
    for (; i < n; i += kStride, k++) {
      s1r += r[i], s1i += q[i];
      s2 += r[i] * r[i] + q[i] * q[i];
    }
    LevelReading::Looked &l = _looked[path];
    l = {l.s1r + static_cast<float>(s1r), l.s1i + static_cast<float>(s1i), l.s2 + static_cast<float>(s2), l.n + k};
    _seen[path] = from + n;
  }
#endif
  static constexpr size_t kStride = LevelReading::kStride;
  // The first sample from `at` on that the gain's watch looks at.
  static size_t to_look_at(size_t at) { return (at + kStride - 1) / kStride * kStride; }
  // The path looked through up to sample `to`, where the combiner did not ask for what lies before it: the
  // samples to look at picked out of the words (kSome: those of one of select mode's blocks at a time).
  void look_up_to(int path, size_t to) {
    constexpr size_t kSome = Combiner::kBlock / kStride;
    uint8_t words[8 * kSome];
    float picked[2 * kSome];  // (floats: nothing fills them first, as it would samples)
    cf *const some = reinterpret_cast<cf *>(picked);
    size_t i = to_look_at(_seen[path]);
    while (i < to) {
      size_t k = 0;
      for (; k < kSome && i < to; k++, i += kStride) std::memcpy(words + 8 * k, _words + 8 * i, 8);
      unpack_path(path, words, k, some);
      LevelReading::look(some, k, _looked[path], 1);
    }
    _seen[path] = std::max(_seen[path], to);
  }

  const uint8_t *_words;
  size_t _ns;  // samples in the bank
  LevelReading::Looked _looked[2];
  size_t _seen[2] = {0, 0};  // how far into the bank each path is looked through
};

}  // namespace kp
