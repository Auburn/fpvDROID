// SPDX-License-Identifier: GPL-2.0-or-later
//
// From a burst's blocks of bits to video, without the AR8030's own receiver.
//
// Each block (MCS 2) is one packet of the link under a systematic error-correcting code: nearly every bit of the packet
// is one of the block's bits, at a fixed place, XOR a fixed bit of its own that differs between the burst's two blocks.
// Ten bits of the payload are not sent at all and come out of the code's check bits. Nothing is learned from a session.
//
// The layout file (made by studying recordings next to a real AR8030 ground radio; not part of fpvDROID): "AR8030L1";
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

// The faster rates read: MCS 3 (QPSK, I and Q a bit each, 548 payload bytes a block), 5 (QPSK again, with less of it
// spare: 836) and 6 (16-QAM, four bits a tone: 1116). One packet a block, every payload bit sent. Of each symbol's
// tones 384 carry data and 24 are pilots. Which rate a burst is at, its two header symbols say. (The rates are the
// ground radio's own numbers; the one above, of 260 bytes, is its MCS 0. Its other steps are -1 and 8 up.)
constexpr int kWideDataTones = 384, kWidePilots = 24, kWidePayload = 1116;
// For each data tone in turn: I > 0, (16-QAM: I inside,) Q > 0, (Q inside); the first in the top bit of the first byte.
using WideBits = std::array<uint8_t, kDataSymbols / 2 * kWideDataTones * 4 / 8>;
using WidePayload = std::array<uint8_t, kWidePayload>;

// A rate's layout, a file of its own: "AR8030W2"; uint16 the MCS, uint16 bits a tone (2 or 4), uint16 payload bytes;
// 24 x 384 uint16, the data tones of each video symbol; 24 x 24 uint16, its pilot tones; 24 x 24 int8, their signs;
// uint16 n of header bits that name the rate, each: uint16 where (the two header symbols' 432 tones in turn), uint8 what
// it is at this rate; 8 x bytes uint16, where in its block each payload bit is; 2 x 8 x bytes bytes, what each is XORed
// with in each block.
struct WideLayout {
  struct Mark {
    uint16_t at;
    uint8_t bit;
  };
  int mcs = 0;
  int bits = 0;  // a tone
  int bytes = 0;
  std::array<uint16_t, kDataSymbols * kWideDataTones> tones;
  std::array<uint16_t, kDataSymbols * kWidePilots> pilots;
  std::array<int8_t, kDataSymbols * kWidePilots> signs;
  std::vector<Mark> header;

  bool load(const std::string &path);
  // A block's payload, and how much of it is video. 0: not video (telemetry, or an empty packet).
  size_t apply(int block, const WideBits &block_bits, WidePayload &payload) const;

private:
  std::vector<uint16_t> _at;
  std::vector<uint8_t> _inv[2];
};

// A 10 MHz link at MCS 6: twice the tones (16-QAM), one packet of 2272 bytes a block, of which the last 2252 are the
// payload. A tone's index here is its subcarrier + 433 (-433..432: the unused ones are counted too). Layout file:
// "AR8030T1"; uint16 the MCS, uint16 payload bytes; 866 x complex float32, symbol 0 as received when it was made;
// 8 x bytes uint16, where in its block each payload bit is (12 symbols x 866 tones x 4 bits, as WideBits has them);
// 2 x 8 x bytes bytes, what each is XORed with in each block.
constexpr int kTones10 = 866, kBlock10 = kDataSymbols / 2 * kTones10 * 4, kPayload10 = 2252;
using Bits10 = std::array<uint8_t, kBlock10 / 8>;
using Payload10 = std::array<uint8_t, kPayload10>;
struct Layout10 {
  int mcs = 0;
  std::array<std::complex<float>, kTones10> reference;
  std::vector<uint32_t> used;  // the tones that carry payload: symbol (0..23) x kTones10 + tone

  bool load(const std::string &path);
  // A block's payload, and how much of it is video. 0: not video (telemetry, or an empty packet).
  size_t apply(int block, const Bits10 &bits, Payload10 &payload) const;

private:
  std::array<uint16_t, kPayload10 * 8> _at;
  std::array<uint8_t, kPayload10 * 8> _inv[2];
};

}  // namespace ar8030
