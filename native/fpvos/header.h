// SPDX-License-Identifier: GPL-2.0-or-later
//
// The frame header of a reply: the 432 bits of its first two symbols (bits 0..431 of the 3024, pilots 0). It is one
// codeword of the 802.16e rate 1/2 code with blocks of 24 (n = 576): 96 bits of fields, 192 known bits (0101...) that are
// not sent, 288 parity bits. The fields are 28 bits of the radio's own (9 and 10 set on a link, 14..17 the reply's
// number), a control message of 52 bits (7 bytes, the last one's low half only) and a CRC-16 of the 80 bits.
//
// MEASURED: which code bit each of the 384 data tones carries (waveform_tables.h) was solved from recorded headers; on
// air the parity bits are turned over. A link's header has the fields' bits 9 and 10 set, a pairing's 8, 9 and 12.
// The field layout is as bkleiner/tinkerglass-mod-fpvos describes it, the control message as Open8030 has it.
#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "../ar8030/ldpc.h"
#include "waveform_tables.h"

namespace kp::header {

using Control = std::array<uint8_t, 7>;

inline Control none() { return {0, 0, 0, 0, 0, 0, 0x08}; }

// (the radio's table ends at 248: past it the entry is 0)
inline uint8_t checksum(const Control &c) {
  static constexpr uint8_t kBasis[8] = {4, 8, 16, 32, 35, 37, 41, 49};
  uint8_t crc = 0;
  for (int i = 1; i < 7; i++) {
    const uint8_t x = uint8_t(crc ^ (i == 6 ? c[size_t(i)] | 0xf0 : c[size_t(i)]));
    crc = 0;
    for (int b = 0; x < 248 && b < 8; b++)
      if (x >> b & 1) crc ^= kBasis[b];
  }
  return crc;
}

// Asks the air unit to send at `mcs` (command 3), or says which rate was last asked for (command 0). Kept until replaced
// (time to live 31).
inline Control rate(int mcs, bool ask) {
  Control c{0, uint8_t(ask ? 0xf3 : 0xf0), 0x05, 0, uint8_t(0xc0 | (mcs + 2)), 0, 0};
  c[0] = checksum(c);
  return c;
}

// The 432 bits. `number`: byte 4 of the reply's 144-byte block, high half.
inline std::vector<uint8_t> bits(int number, const Control &control, bool pairing = false) {
  constexpr int kZ = 24, kRows = 12, kInfo = kRows * kZ;
  std::array<uint8_t, kInfo> info{};
  for (int i = 96; i < kInfo; i++) info[size_t(i)] = uint8_t(i & 1);
  info[9] = 1;
  if (pairing) info[8] = info[12] = 1;
  else info[10] = 1;
  for (int i = 0; i < 4; i++) info[size_t(14 + i)] = uint8_t(number >> i & 1);
  for (int i = 0; i < 52; i++) info[size_t(28 + i)] = uint8_t(control[size_t(i / 8)] >> (i % 8) & 1);
  uint16_t crc = 0;
  for (int i = 0; i < 80; i++) {
    crc = uint16_t(crc ^ (info[size_t(i)] << 15));
    crc = uint16_t((crc << 1) ^ (crc & 0x8000 ? 0x1021 : 0));
  }
  for (int i = 0; i < 16; i++) info[size_t(80 + i)] = uint8_t(crc >> (15 - i) & 1);

  // the parity, as ar8030::Code::parity does it with blocks of 96
  const ar8030::Code::Rows rows = ar8030::Code::base(ar8030::Code::Rate::Half);
  std::array<uint8_t, kInfo> s{}, p{};
  int first[kRows];
  for (int r = 0; r < kRows; r++) {
    first[r] = -1;
    for (const ar8030::Code::Edge &e : rows[size_t(r)]) {
      const int col = e.col / ar8030::Code::kZ * kZ, shift = e.shift * kZ / ar8030::Code::kZ;
      if (col < kInfo)
        for (int i = 0; i < kZ; i++) s[size_t(r * kZ + i)] ^= info[size_t(col + (i + shift) % kZ)];
      else if (col == kInfo)
        first[r] = shift;
    }
  }
  int one = 0;
  for (int r = 0; r < kRows; r++)
    if (first[r] >= 0 && std::count(first, first + kRows, first[r]) % 2) one = first[r];
  for (int i = 0; i < kZ; i++)
    for (int r = 0; r < kRows; r++) p[size_t((i + one) % kZ)] ^= s[size_t(r * kZ + i)];
  for (int r = 0; r + 1 < kRows; r++)
    for (int i = 0; i < kZ; i++)
      p[size_t((r + 1) * kZ + i)] = uint8_t(s[size_t(r * kZ + i)] ^ (r ? p[size_t(r * kZ + i)] : 0) ^
                                            (first[r] >= 0 ? p[size_t((i + first[r]) % kZ)] : 0));

  std::vector<uint8_t> out(432, 0);
  int j = 0;
  for (int at = 0; at < 432; at++) {
    const int tone = at % 216, carrier = tone + (tone >= 108);
    if (carrier % 9 == 8 - 3 * (at / 216)) continue;  // a pilot
    const int k = wave::kHeaderBit[j++];
    out[size_t(at)] = uint8_t(k < 96 ? info[size_t(k)] : p[size_t(k - 96)] ^ 1);
  }
  return out;
}

}  // namespace kp::header
