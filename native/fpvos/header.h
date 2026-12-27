// SPDX-License-Identifier: GPL-2.0-or-later
//
// The frame header of a reply: the 432 bits of its first two symbols (bits 0..431 of the 3024, pilots 0). It is one
// codeword of the 802.16e rate 1/2 code with blocks of 24 (n = 576): 96 bits of fields, 192 known bits (0101...) that are
// not sent, 288 parity bits. The fields are 28 bits of the radio's own (9 and 10 set on a link, 14..17 the reply's
// number), a control message of 52 bits (7 bytes, the last one's low half only) and a CRC-16 of the 80 bits.
//
// MEASURED: kPlace (which code bit each of the 384 data tones carries, and whether it is turned over) was solved from the
// headers of 130,663 recorded replies (2026-12-24): 8,770 different ones come out without a bit wrong. Tones whose code
// bits never differed in any recording (fields always the same) may be swapped among themselves; no message below tells.
// The field layout is as bkleiner/tinkerglass-mod-fpvos describes it, the control message as Open8030 has it.
#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "../ar8030/ldpc.h"

namespace kp::header {

using Control = std::array<uint8_t, 7>;

// code bit | turned << 9, for each data tone in turn
constexpr uint16_t kPlace[384] = {
    823, 822, 361, 816, 715, 710, 221, 612, 799, 694, 305, 296, 119, 662, 237, 656,
    47, 2, 893, 804, 695, 210, 1, 584, 155, 178, 721, 836, 591, 290, 745, 220,
    895, 278, 885, 260, 175, 138, 881, 0, 111, 770, 653, 800, 3, 610, 105, 4,
    279, 806, 213, 104, 7, 6, 621, 40, 99, 174, 5, 636, 323, 314, 785, 360,
    11, 54, 93, 696, 647, 698, 573, 828, 19, 326, 257, 756, 199, 602, 185, 784,
    891, 30, 813, 712, 887, 62, 521, 256, 15, 522, 289, 172, 295, 18, 613, 688,
    771, 118, 137, 276, 95, 818, 365, 640, 787, 634, 601, 564, 139, 374, 53, 728,
    167, 338, 125, 796, 31, 582, 29, 876, 83, 754, 13, 604, 815, 194, 789, 824,
    179, 774, 197, 252, 839, 842, 629, 320, 91, 86, 225, 196, 779, 666, 133, 8,
    123, 350, 17, 884, 23, 674, 249, 280, 763, 270, 805, 36, 739, 318, 297, 64,
    347, 22, 181, 812, 831, 134, 33, 12, 223, 286, 309, 76, 639, 758, 241, 192,
    291, 110, 205, 852, 35, 218, 121, 264, 63, 26, 165, 20, 655, 34, 889, 308,
    307, 38, 313, 140, 751, 342, 41, 136, 27, 166, 641, 888, 675, 670, 57, 28,
    775, 362, 661, 608, 51, 298, 173, 720, 299, 130, 321, 692, 283, 718, 329, 736,
    783, 50, 21, 80, 151, 750, 81, 112, 719, 126, 345, 24, 159, 778, 701, 108,
    723, 146, 177, 88, 627, 42, 201, 240, 855, 58, 597, 716, 195, 866, 333, 760,
    43, 222, 25, 676, 847, 370, 269, 344, 187, 302, 829, 840, 39, 322, 777, 860,
    315, 878, 837, 48, 331, 14, 861, 188, 567, 590, 773, 780, 67, 762, 853, 120,
    219, 890, 589, 680, 879, 702, 657, 16, 871, 46, 729, 848, 71, 606, 353, 132,
    107, 254, 681, 116, 75, 846, 49, 32, 355, 738, 69, 148, 615, 614, 625, 68,
    339, 106, 669, 232, 235, 346, 609, 724, 883, 746, 253, 332, 767, 282, 741, 236,
    571, 654, 357, 84, 643, 230, 37, 356, 191, 594, 337, 228, 659, 382, 705, 892,
    363, 74, 73, 368, 171, 726, 673, 668, 759, 870, 45, 568, 743, 66, 281, 864,
    863, 202, 153, 44, 243, 274, 577, 672, 599, 682, 797, 60, 215, 114, 757, 152};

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
inline std::vector<uint8_t> bits(int number, const Control &control) {
  constexpr int kZ = 24, kRows = 12, kInfo = kRows * kZ;
  std::array<uint8_t, kInfo> info{};
  for (int i = 96; i < kInfo; i++) info[size_t(i)] = uint8_t(i & 1);
  info[9] = info[10] = 1;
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
    const int k = kPlace[j] & 511;
    out[size_t(at)] = uint8_t((k < 96 ? info[size_t(k)] : p[size_t(k - 96)]) ^ (kPlace[j] >> 9));
    j++;
  }
  return out;
}

}  // namespace kp::header
