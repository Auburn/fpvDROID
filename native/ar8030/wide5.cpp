// SPDX-License-Identifier: GPL-2.0-or-later
#include "wide5.h"

#include <algorithm>
#include <cstring>

namespace ar8030 {
namespace {

constexpr int kThird = Code::kN / 3, kRow = 48;  // the interleaver goes by thirds of a codeword, and rows of tones

// Which bit of a third each place in a row pattern is. Taken from our own recordings (the replies' table); it has no rule
// that we know, all the rest does.
constexpr uint16_t kInThird[kThird] = {
    395, 30, 241, 72, 127, 646, 297, 540, 523, 614, 441, 168, 227, 18, 749, 320, 39, 14, 229, 592, 239, 406, 469, 220,
    139, 234, 137, 488, 403, 678, 637, 272, 427, 334, 289, 80, 495, 634, 85, 620, 707, 522, 193, 632, 87, 422, 541, 480,
    375, 558, 209, 180, 639, 438, 449, 44, 283, 102, 381, 404, 439, 586, 473, 136, 599, 574, 329, 328, 511, 198, 153, 572,
    667, 506, 141, 736, 475, 218, 417, 296, 183, 254, 657, 740, 655, 578, 705, 204, 339, 90, 733, 184, 179, 250, 361, 376,
    551, 214, 489, 648, 207, 602, 257, 92, 443, 710, 365, 432, 323, 398, 145, 672, 163, 566, 277, 720, 367, 518, 425, 508,
    167, 742, 45, 688, 83, 158, 213, 352, 363, 82, 681, 148, 111, 42, 697, 668, 471, 138, 653, 36, 615, 670, 641, 336,
    399, 342, 693, 324, 675, 394, 677, 588, 311, 682, 445, 440, 407, 494, 433, 128, 607, 482, 65, 48, 195, 538, 369, 76,
    307, 26, 525, 756, 19, 270, 553, 0, 255, 242, 341, 760, 563, 594, 737, 140, 379, 130, 557, 564, 103, 638, 561, 112,
    95, 58, 741, 316, 43, 310, 373, 544, 507, 22, 429, 536, 35, 382, 457, 436, 287, 426, 169, 364, 459, 754, 761, 340,
    731, 410, 685, 528, 247, 366, 501, 280, 351, 698, 597, 268, 571, 762, 581, 8, 647, 246, 13, 4, 387, 702, 9, 472,
    671, 106, 177, 636, 423, 66, 157, 20, 631, 114, 273, 356, 11, 622, 665, 408, 687, 662, 601, 172, 135, 86, 477, 744,
    119, 434, 105, 24, 499, 302, 485, 144, 415, 454, 465, 348, 359, 618, 589, 344, 295, 554, 101, 548, 259, 462, 89, 456,
    623, 370, 17, 236, 131, 186, 173, 752, 27, 606, 53, 640, 503, 450, 709, 224, 591, 598, 293, 700, 635, 294, 509, 704,
    727, 206, 225, 372, 467, 34, 421, 400, 431, 498, 49, 156, 455, 658, 413, 256, 67, 190, 97, 596, 327, 546, 725, 552,
    347, 706, 325, 460, 759, 98, 669, 288, 107, 350, 537, 160, 15, 282, 69, 64, 743, 418, 713, 524, 275, 514, 269, 696,
    659, 430, 409, 512, 303, 274, 753, 152, 343, 470, 33, 396, 267, 122, 461, 692, 155, 126, 337, 452, 143, 50, 513, 228,
    371, 362, 41, 196, 23, 210, 205, 312, 451, 78, 533, 676, 383, 486, 357, 716, 683, 610, 245, 660, 171, 534, 765, 176,
    315, 526, 5, 712, 223, 338, 645, 12, 679, 626, 745, 576, 215, 650, 493, 388, 519, 510, 649, 52, 31, 642, 161, 476,
    587, 38, 237, 120, 619, 170, 721, 644, 539, 238, 181, 560, 767, 6, 265, 252, 75, 70, 109, 104, 263, 550, 505, 16,
    187, 446, 377, 192, 191, 2, 673, 124, 535, 306, 189, 516, 91, 314, 729, 532, 583, 414, 497, 212, 527, 150, 401, 604,
    411, 354, 93, 260, 723, 750, 565, 56, 211, 194, 309, 200, 751, 162, 121, 60, 699, 502, 333, 728, 331, 734, 585, 504,
    651, 466, 661, 40, 575, 146, 393, 428, 555, 582, 253, 132, 603, 46, 481, 680, 115, 666, 529, 384, 447, 330, 233, 284,
    487, 346, 701, 68, 59, 686, 613, 600, 271, 690, 437, 484, 747, 202, 625, 188, 491, 562, 125, 496, 219, 590, 25, 580,
    175, 10, 545, 100, 99, 134, 113, 444, 7, 570, 621, 612, 531, 766, 281, 248, 479, 74, 345, 724, 663, 326, 549, 732,
    711, 722, 349, 500, 299, 318, 149, 216, 63, 458, 305, 652, 147, 154, 313, 664, 51, 178, 397, 116, 203, 94, 689, 656,
    543, 322, 389, 332, 763, 726, 1, 448, 579, 54, 285, 420, 567, 174, 593, 96, 559, 358, 37, 28, 595, 266, 609, 164,
    695, 674, 57, 392, 355, 654, 757, 84, 463, 278, 405, 412, 435, 694, 77, 208, 755, 390, 569, 616, 243, 222, 577, 568,
    159, 298, 249, 684, 391, 378, 61, 264, 279, 166, 385, 468, 3, 286, 73, 292, 703, 530, 197, 764, 123, 262, 301, 464,
    643, 142, 201, 276, 235, 490, 165, 360, 79, 386, 217, 108, 251, 442, 573, 416, 419, 478, 117, 424, 611, 758, 129, 240,
    47, 402, 21, 380, 715, 226, 717, 628, 231, 62, 517, 584, 691, 714, 633, 32, 719, 374, 185, 748, 739, 738, 605, 232,
    199, 110, 453, 308, 735, 258, 353, 88, 547, 118, 261, 556, 483, 474, 29, 520, 291, 542, 521, 368, 335, 290, 81, 708,
    151, 730, 617, 492, 55, 630, 221, 304, 71, 718, 629, 244, 319, 230, 321, 608, 627, 182, 133, 300, 515, 746, 317, 624};

// Sum of the terms so many places back.
std::vector<uint8_t> sequence(std::vector<uint8_t> start, size_t a, size_t b, size_t n) {
  while (start.size() < n) start.push_back(start[start.size() - a] ^ start[start.size() - b]);
  return start;
}
const std::vector<uint8_t> &tone_signs() {
  static const std::vector<uint8_t> s = sequence({0, 0, 0, 1, 0, 1, 1, 1, 0, 0, 0}, 2, 11, 2047);
  return s;
}
inline int carrier_of(int tone) { return tone + (tone >= 216); }  // DC counted
inline uint8_t sign_of(int carrier, int symbol) { return tone_signs()[size_t(carrier - symbol + 2 * 2047) % 2047]; }

uint16_t crc16(const uint8_t *p, size_t n) {
  uint16_t s = 0;
  while (n--) {
    s = uint16_t(s ^ (*p++ << 8));
    for (int i = 0; i < 8; i++) s = uint16_t((s << 1) ^ (s & 0x8000 ? 0x1021 : 0));
  }
  return s;
}

constexpr int kTurns = 14;

// The MAC packet: 58, one byte, its CRC low byte first, number, 0, length of the control message, payloads; 4 bytes a
// payload (length << 12 | flags << 8 | port); the control message, filled out to 4 bytes; the payloads.
void parse(const uint8_t *in, size_t size, Wide5::Packet &p) {
  if (size < 8 || in[0] != 0x58) return;
  const size_t control = in[6], count = in[7];
  size_t at = 8 + 4 * count + ((control + 3) & ~size_t(3));
  if (count > p.parts.size() || at > size) return;
  p.sequence = in[4];
  p.control_at = uint16_t(8 + 4 * count), p.control_size = uint16_t(control);
  for (size_t i = 0; i < count; i++) {
    const uint8_t *d = in + 8 + 4 * i;
    const uint32_t said = d[0] | d[1] << 8 | d[2] << 16 | uint32_t(d[3]) << 24;
    const size_t n = said >> 12;
    if (at + n > size) return;
    p.parts[size_t(p.count++)] = {uint8_t(said & 255), uint16_t(at), uint16_t(n)};
    at += n;
  }
}

}  // namespace

const std::array<RateMark, 12> kRateMarks = {{{58, {1, 0, 1}}, {79, {0, 0, 0}}, {247, {1, 0, 1}}, {272, {0, 0, 0}}, {299, {1, 0, 1}}, {334, {0, 1, 0}}, {337, {1, 1, 0}}, {338, {0, 1, 0}}, {466, {1, 1, 0}}, {641, {0, 0, 1}}, {710, {0, 1, 0}}, {730, {0, 0, 1}}}};

Wide5::Wide5(int rate, int mhz) {
  if (!known(rate, mhz)) return;
  const int per = mhz / 5;  // times the tones, codewords and parts of 5 MHz
  mcs = rate, width = mhz, bits = rate == 0 ? 1 : rate < 6 ? 2 : rate < 10 ? 4 : 6, words = 2 * bits * per;
  const Code::Rate code = rate == 10 ? Code::Rate::TwoThirds : rate == 5 || rate == 8 ? Code::Rate::ThreeQuarters : Code::Rate::Half;
  _rows = Code::base(code), _info = Code::kN - int(_rows.size()) * Code::kZ, _parts = (rate == 10 ? 3 : rate == 6 ? 2 : 1) * per;

  // every ninth carrier is a pilot or empty, in turns; which ninth moves with the symbol
  for (int s = 0; per == 1 && s < kSymbols; s++) {
    const int pilot = (11 + 9 * s + 3 * (s / 2 % 3)) % 18;
    int d = 0, q = 0;
    for (int t = 0; t < 432; t++) {
      const int c = carrier_of(t);
      if (c % 18 == pilot) {
        signs[size_t(s * kPilots + q)] = sign_of(c, s) ? 1 : -1;
        pilots[size_t(s * kPilots + q++)] = uint16_t(t);
      } else if (c % 9 != pilot % 9) {
        tones[size_t(s * kTones + d++)] = uint16_t(t);
      }
    }
  }

  // where each bit of a block, in the order of its places on air, is among the codewords'
  const int n = words * Code::kN, thirds = 3 * words;
  const int moved = per == 4 ? 3 : per == 2 ? 5 : 0;  // (rows of tones the pattern moves at each tone, 10 and 20 MHz)
  _at.resize(size_t(n));
  for (int p = 0; p < n; p++) {
    const int step = p / bits, row = step / kRow, u = 34 + 8 * (row / (8 * per)) - (row % (8 * per)) / per;
    const bool later = per == 1 ? u % 3 != 1 : row % 2;
    const int v = (u + (later ? kRow : 0) + 27 * (step % kRow)) % 96;
    const int in = (p + (bits == 1 ? 0 : kThird / 2) + 240 * (bits - 1 - p % bits) + kRow * moved * bits * (step + 1)) % kThird;
    // (six bits a tone do not divide the 96: which sixteenth of its third the bit is in settles it)
    const int third = bits == 6 ? (thirds / 6 * v + 15 - (2 + 11 * (in % kRow) + 16 - in / kRow) % 16) / 16 : v / (96 / thirds);
    _at[size_t(third * kThird + kInThird[in])] = uint32_t(p);
  }
  // each video symbol's data tones, lowest first, counted as their signs are: 0 is carrier -216 at 5 MHz (DC counted),
  // the DC carrier at 10 MHz, carrier -432 at 20 MHz
  const int tones_each = kTones * per, edge = 216 * per, zero = per == 1 ? 216 : per == 2 ? 0 : -432;
  std::vector<int> at_sign;
  at_sign.reserve(size_t(kSymbols * tones_each));
  for (int s = 0; s < kSymbols; s++) {
    const int reserved = per == 1 ? (11 + 9 * s + 3 * (s / 2 % 3)) % 9 : (2 + 3 * (s / 2 % 3)) % 9;
    for (int k = -edge; k <= edge; k++)
      if (k && (per == 1 ? (k + 216) % 9 : (k % 9 + 9) % 9) != reserved) at_sign.push_back(k + zero);
  }
  for (int half = 0; half < 2; half++) {
    _flip[half].resize(size_t(n));
    for (int i = 0; i < n; i++) {
      const int p = int(_at[size_t(i)]), symbol = half * kSymbols / 2 + p / (tones_each * bits), axis = bits / 2;
      const int tone = at_sign[size_t(symbol * tones_each + p / bits % tones_each)], bit = p % bits;
      // only a point's two signs are turned over by the tone, the in-phase one once more on even symbols
      // (MCS 0: one bit a tone, on the in-phase axis)
      uint8_t f = axis && bit % axis ? 0 : uint8_t(sign_of(tone, symbol) ^ ((!axis || bit < axis) && symbol % 2 == 0));
      _flip[half][size_t(i)] = f ^ (i % Code::kN < _info);  // (and the data against the parity)
    }
  }
  _scramble = sequence({0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 0, 1, 1}, 14, 15, size_t(words * _info));
}

int Wide5::decode(int half, const int8_t *soft, Packet &packet, int *fixed) const {
  int turns = 0;
  packet.turns = 0;
  packet.ok = false, packet.count = 0, packet.control_at = packet.control_size = 0;
  packet.data.fill(0);
  if (fixed) *fixed = 0;
  const int checks = int(_rows.size()) * Code::kZ;
  int left = 0;
  for (int w = 0; w < words; w++) {
    const uint32_t *at = &_at[size_t(w * Code::kN)];
    const uint8_t *flip = &_flip[half & 1][size_t(w * Code::kN)];
    int16_t llr[Code::kN];
    uint8_t was[Code::kN];
    int blank = 0;
    for (int i = 0; i < Code::kN; i++) {
      blank += !soft[at[i]];
      llr[i] = int16_t(flip[i] ? soft[at[i]] : -soft[at[i]]);
      was[i] = llr[i] < 0;
    }
    int known = 0;
    const int off = Code::failing(_rows, llr, known);
    // (noise fails half its checks: past two in five it is left alone, which spares the work of trying)
    // (with more places blank than the code has checks, anything fits: all blank would pass as a word of zeros)
    if (blank > Code::kN - _info || off * 5 > known * 2 || ((off || known < checks) && !Code::solve(_rows, llr, nullptr, kTurns, &turns))) {
      left++;
      continue;
    }
    if (fixed && (off || blank))
      for (int i = 0; i < Code::kN; i++) *fixed += uint8_t(llr[i] < 0) != was[i];
    for (int i = 0; i < _info; i++) {
      const size_t to = size_t(w * _info + i);
      packet.data[to >> 3] |= uint8_t(uint8_t((llr[i] < 0) ^ _scramble[to]) << (7 - (to & 7)));
    }
  }
  packet.turns = words ? turns * 100 / words : 0;
  if (left) return left;
  // the parts' insides, one behind the other: 5 bytes ahead of each and its CRC taken off
  const size_t part = size_t(part_bytes());
  size_t n = 0;
  for (int k = 0; k < _parts; k++)
    if (crc16(&packet.data[size_t(k) * part], part)) return 0;  // (the code was content, but this is no block)
  const size_t said = size_t(packet.data[0] << 8 | packet.data[1]);
  for (int k = 0; k < _parts; k++, n += part - 7) std::memmove(&packet.data[n], &packet.data[size_t(k) * part + 5], part - 7);
  packet.ok = true;
  parse(packet.data.data(), std::min(n, said), packet);
  return 0;
}

std::vector<uint8_t> Wide5::encode(int half, const std::vector<uint8_t> &data) const {
  std::vector<uint8_t> out(size_t(words * Code::kN));
  for (int w = 0; w < words; w++) {
    std::vector<uint8_t> word(static_cast<size_t>(_info));
    for (int i = 0; i < _info; i++) {
      const size_t from = size_t(w * _info + i);
      word[size_t(i)] = uint8_t((data[from >> 3] >> (7 - (from & 7)) & 1) ^ _scramble[from]);
    }
    const std::vector<uint8_t> parity = Code::parity(_rows, word);
    word.insert(word.end(), parity.begin(), parity.end());
    for (int i = 0; i < Code::kN; i++)
      out[_at[size_t(w * Code::kN + i)]] = word[size_t(i)] ^ _flip[half & 1][size_t(w * Code::kN + i)];
  }
  return out;
}

}  // namespace ar8030
