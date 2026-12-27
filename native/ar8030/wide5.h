// SPDX-License-Identifier: GPL-2.0-or-later
//
// From a block's soft bits to the packet in it: a 5 MHz link's faster rates (MCS 3, 5, 6, 8, 10), a 10 MHz link's (MCS
// 6, 8, 10) and a 20 MHz link's (MCS 6, 8). Everything is worked out here, no layout file is read. A block is 12 video
// symbols of 384, 768 or 1536 data tones.
//
//   MCS   a tone    code (802.16e, n = 2304)   codewords at 5 MHz   parts at 5 MHz, each closed by its CRC-16
//   3     QPSK      1/2                        4                    1 x 576 bytes
//   5     QPSK      3/4 B                      4                    1 x 864
//   6     16-QAM    1/2                        8                    2 x 576
//   8     16-QAM    3/4 B                      8                    1 x 1728
//   10    64-QAM    2/3 A                      12                   3 x 768
//
// At 10 MHz there are twice the codewords and parts, at 20 MHz four times.
//
// MEASURED: places, signs and scrambling equal those learned from recordings, bit for bit (2026-12-24): 5 MHz MCS 3, 5
// and 6; 10 MHz MCS 6; 20 MHz MCS 6 (all but a few of the learned bits). The other rates follow the same rules (as
// bkleiner/tinkerglass-mod-fpvos describes them) and have not been checked against a recording.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "ldpc.h"

namespace ar8030 {

class Wide5 {
public:
  static constexpr int kSymbols = 24, kTones = 384, kPilots = 24;  // of video in a burst; a symbol's
  // (kPlaces: a 5 MHz block's at most. kMostData: 20 MHz at MCS 8.)
  static constexpr int kMostBits = 6, kPlaces = kSymbols / 2 * kTones * kMostBits, kMostData = 6912;

  // What a block carries. The packet may hold several payloads (port 3: the camera app's messages, 4: video).
  struct Packet {
    struct Part {
      uint8_t port;
      uint16_t at, size;
    };
    bool ok = false;  // the CRCs are right
    uint16_t control_at = 0, control_size = 0;  // the control message in data (an idle air unit sends nothing else)
    uint8_t sequence = 0;
    int turns = 0;  // decoder passes a code word, in hundredths (0: none were needed)
    int count = 0;
    std::array<Part, 16> parts;
    std::array<uint8_t, kMostData> data;
  };

  explicit Wide5(int mcs, int width = 5);  // width: the link's, MHz
  static bool known(int mcs, int width = 5) {
    if (width == 5) return mcs == 0 || mcs == 3 || mcs == 5 || mcs == 6 || mcs == 8 || mcs == 10;
    return (width == 10 && (mcs == 6 || mcs == 8 || mcs == 10)) || (width == 20 && (mcs == 6 || mcs == 8));
  }

  int mcs = 0, width = 0, bits = 0, words = 0;  // bits: a tone
  // 5 MHz only: where a burst's data tones and pilots are (0..431, the DC place not counted), and the pilots' signs. The
  // same at every rate.
  std::array<uint16_t, kSymbols * kTones> tones;
  std::array<uint16_t, kSymbols * kPilots> pilots;
  std::array<int8_t, kSymbols * kPilots> signs;

  // half: 0 or 1, which block of the burst. soft: places() values (12 symbols x the data tones, the lowest first, x
  // bits), positive for a 1. Returns the codewords left
  // wrong; fixed: bits put right. Safe to call from several threads.
  int decode(int half, const int8_t *soft, Packet &packet, int *fixed = nullptr) const;
  // The other way, for tests: a block's data bytes (data_bytes() of them, CRCs included) to its bits as sent.
  std::vector<uint8_t> encode(int half, const std::vector<uint8_t> &data) const;
  int places() const { return words * Code::kN; }
  int data_bytes() const { return words * _info / 8; }
  int part_bytes() const { return data_bytes() / _parts; }

private:
  Code::Rows _rows;
  int _info = 0, _parts = 1;       // data bits a codeword
  std::vector<uint32_t> _at;       // where in the block each codeword's bits are
  std::vector<uint8_t> _flip[2];   // is it sent turned over?
  std::vector<uint8_t> _scramble;  // the data bits'
};

// The header bits that tell MCS 3, 5 and 6 apart: where (the two header symbols' 432 tones in turn), and what they are.
struct RateMark {
  uint16_t at;
  uint8_t bit[3];
};
extern const std::array<RateMark, 12> kRateMarks;

}  // namespace ar8030
