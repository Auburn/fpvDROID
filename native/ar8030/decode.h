// SPDX-License-Identifier: GPL-2.0-or-later
//
// From a burst's blocks of bits to video, without the AR8030's own receiver.
//
// Each block (MCS 2) is one packet of the link under a systematic error-correcting code: nearly every bit of the packet
// is one of the block's bits, at a fixed place, XOR a fixed bit of its own that differs between the burst's two blocks.
// Ten bits of the payload are not sent at all and come out of the code's check bits. Nothing is learned from a session.
//
// The layout file (made by studying recordings next to a real AR8030 ground radio; in the app's assets/fpvos): "AR8030L1";
// 432 x complex float32, symbol 0 as received when it was made; 24 x 400 bytes, the bit by which a tone's two copies
// differ; 24 x 400 uint16, which of the 432 used tones carry data in each video symbol; 2080 uint16, where in its
// block each payload bit is; 2 x 2080 bytes, what each is XORed with in each block; uint16 n of unsent bits, each:
// uint16 which, uint8 m checks; uint16 n of checks that a video block passes, each. A check: uint16 length, that many
// uint16 places in the block, 2 bytes the parity expected in each block.
#pragma once
#include <array>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ar8030 {

constexpr int kTones = 432, kDataSymbols = 24, kDataTones = 400, kBlockBits = 12 * kTones, kPayload = 260;

using Bits = std::array<uint8_t, kBlockBits / 8>;  // first tone of the first symbol in the top bit of the first byte
using Payload = std::array<uint8_t, kPayload>;

struct Layout {
  std::array<std::complex<float>, kTones> reference;
  std::array<uint8_t, kDataSymbols * kDataTones> pattern;
  std::array<uint16_t, kDataSymbols * kDataTones> tones;

  bool load(const std::string &path);
  // A block's payload, and how much of it is video (the rest is zeros). 0: not a block of video.
  size_t apply(int block, const Bits &bits, Payload &payload) const;

private:
  struct Check {
    std::vector<uint16_t> at;
    uint8_t parity[2];
  };
  struct Unsent {
    uint16_t bit;
    std::vector<Check> checks;
  };
  std::array<uint16_t, kPayload * 8> _at;
  std::array<uint8_t, kPayload * 8> _inv[2];
  std::vector<Unsent> _unsent;
  std::vector<Check> _video;
};

// Of each symbol of a faster rate (wide5.h) this many tones carry data and this many are pilots.
constexpr int kWideDataTones = 384, kWidePilots = 24;

}  // namespace ar8030
