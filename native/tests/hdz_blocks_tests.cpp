// kp_hdz_blocks_tests: HDZero's block decoder by itself, no samples (ctest: "hdz_blocks"): what a block's bits stand
// for (dsp/hdz/block_code.h) and the pixels they make (dsp/hdz/block_pixels.h), in 32- and in 16-bit floats. What a Hide
// makes of blocks received badly is kp_hdz_hide_tests' (hdz_hide_tests.cpp).
//
//   kp_hdz_blocks_tests          every case; exits 1 if any fails
//   kp_hdz_blocks_tests -v       ... with what the pixels' case measures
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <random>
#include <vector>

#include "block_code.h"
#include "blocks.h"
#include "hdz_tests.h"
#include "hdz_tx.h"
#include "mode.h"
#include "tables.h"

static hdz::block::Bits pack(const uint8_t *bits, int n) {
  unsigned __int128 x = 0;
  for (int i = 0; i < n; i++) x = x << 1 | (bits[i] & 1);
  return {x << (128 - n)};
}
static void luma_coefficients(const uint8_t *bits, int32_t out[64], const hdz::Unit &kind) {
  std::fill(out, out + 64, 0), hdz::block::luma(pack(bits, 4 * kind.luma), out);
}
static void chroma_coefficients(const uint8_t *bits, int32_t out[64], const hdz::Unit &kind) {
  std::fill(out, out + 64, 0), hdz::block::chroma(pack(bits, 4 * kind.chroma), out);
}

// The values a block's bits stand for (block_code.h luma, chroma), on blocks made by hand: the steps by where a group
// starts (more than 48 and more than 64 bits before it), a size of 0 by its sign, bits past the block's end read as 0
// (a size cut by the end, a group wholly past it), and the codes kepyur's tables had left unread.
static void the_block_values() {
  using hdztx::detail::put;
  uint8_t b[88];
  int32_t c[64];
  const auto header = [&](int code, int v4, int cf, int v12, int v16, int v24) {
    std::fill(b, b + 88, 0);
    put(b, 0, 6, code), put(b, 6, 3, v4), put(b, 9, 4, cf), put(b, 13, 3, v12), put(b, 16, 3, v16), put(b, 19, 2, v24);
  };
  const auto same = [&](int first, std::initializer_list<int32_t> want) {
    bool ok = true;
    int k = first;
    for (int32_t w : want) ok = ok && c[k++] == w;
    if (!ok) {
      std::fprintf(stderr, "coefficients from %d:", first);
      for (size_t i = 0; i < want.size(); i++) std::fprintf(stderr, " %d", c[first + int(i)]);
      std::fprintf(stderr, "\n");
    }
    return ok;
  };
  // every group: code 42 = an 8-bit mean and level-1 values of 2 bits, so 4 to 7 start at bit 39
  header(42, 2, 12, 1, 2, 3);
  b[21] = 1, put(b, 25, 8, 100);        // the mean: -100
  b[23] = 1, put(b, 33, 2, 2);          // level 1: +2, -0, +0
  b[39] = b[41] = 1, put(b, 43, 2, 3), put(b, 49, 2, 1);  // 4 to 7 (2 bits): -3, +0, -0, +1; 8 to 11 start at 51
  b[53] = b[54] = 1, put(b, 55, 2, 1), put(b, 59, 4, 9);  // 8 to 11, code 12 = widths 2, 2, 4, 4: +1, +0, -9, -0
  b[69] = b[70] = 1, b[71] = b[73] = 1;                   // 12 to 15 from 67 (1 bit): +1, +0, -1, -0
  b[76] = b[77] = 1, put(b, 83, 2, 3), b[87] = 1;         // 16 to 23 from 75 (2 bits): +3, -0, a -2 cut to its top bit
  luma_coefficients(b, c, hdz::kUnit62);
  CHECK(same(0, {-100 * 1024, 2 * 1024, -512, 384}));
  CHECK(same(4, {-3 * 2048, 768, -1024, 2048}));
  CHECK(same(8, {2048, 768, -9 * 2048, -1024}));        // starts at 51: 2 low bits dropped
  CHECK(same(12, {4096, 768, -4096, -1024}));           // starts past 64: 3 dropped, the zeros as before
  CHECK(same(16, {3 * 3072, 0, -2 * 3072, 0, 0, 0, 0, 0}));  // past 64: 2 dropped; a 0 is 0; the cut size counts
  CHECK(same(24, {0, 0, 0, 0, 0, 0, 0, 0}));            // wholly past the end, and a 0 there is 0
  for (int k = 32; k < 64; k++) CHECK(c[k] == 0);
  // groups with a width wholly past the end are sizes of 0 with a plus sign; with no width they are nothing
  header(48, 7, 1, 1, 1, 1);  // level-1 values of 8 bits: 4 to 7 from 57, 8 to 11 from 89
  luma_coefficients(b, c, hdz::kUnit62);
  CHECK(same(0, {0, 384, 384, 384, 768, 768, 768, 768, 768, 768, 768, 768, 768, 768, 768, 768}));
  CHECK(same(16, {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}));
  header(48, 7, 0, 0, 0, 0);
  luma_coefficients(b, c, hdz::kUnit62);
  CHECK(same(8, {0, 0, 0, 0, 0, 0, 0, 0}));
  // the switch points: 8 to 11 starting at 64 and at 65, 12 to 15 after them
  header(45, 3, 1, 1, 0, 0), b[68] = 1, b[76] = 1;  // code 45: 8 + 3 x 5 bits, 4 to 7 from 48, 8 to 11 from 64
  luma_coefficients(b, c, hdz::kUnit62);
  CHECK(c[8] == 2048 && c[12] == 4096);
  header(6, 3, 1, 0, 0, 0), b[69] = 1;  // code 6: 6 + 3 x 6 bits, 4 to 7 from 49, 8 to 11 from 65
  luma_coefficients(b, c, hdz::kUnit62);
  CHECK(c[8] == 4096);
  // 16 to 23 starting at 48, at 49 and at 65; 24 to 31 after them, always on the low bits
  header(45, 0, 0, 0, 1, 1), b[56] = 1, b[64] = 1, b[72] = 1;
  luma_coefficients(b, c, hdz::kUnit62);
  CHECK(c[16] == 768 && c[24] == -768);
  header(6, 0, 0, 0, 1, 0), b[57] = 1;
  luma_coefficients(b, c, hdz::kUnit62);
  CHECK(c[16] == 2 * 768);
  header(6, 3, 0, 0, 1, 0), b[73] = 1;
  luma_coefficients(b, c, hdz::kUnit62);
  CHECK(c[16] == 4 * 768);
  // the codes found: 53 = a 1-bit mean and level-1 values of 5 bits; the 8-11 field's 4 = widths 0, 0, 3, 3
  header(53, 1, 4, 0, 0, 0);
  b[25] = 1, put(b, 26, 5, 17), b[45] = 1;  // 4 to 7 from 41 (1 bit), 8 to 11 from 49
  b[50] = 1, put(b, 53, 3, 5);
  luma_coefficients(b, c, hdz::kUnit62);
  CHECK(same(0, {1024, 17 * 1024, 384, 384, 2048, 768, 768, 768}));
  CHECK(same(8, {768, -1024, 5 * 2048, 768}));
  for (int code : {51, 52, 54}) CHECK(hdz::LUMA_TAB[size_t(code)].L >= 0);
  for (const hdz::Ab &ab : hdz::CFIELD) CHECK(ab.a >= 0 && ab.b >= 0);

  // colour: code 9 = a 2-bit mean, level-1 values of 1 bit; 4 to 7 from 19 (1 bit), 8 to 15 from 27 (1 bit)
  uint8_t cb[36] = {};
  put(cb, 0, 5, 9), put(cb, 5, 3, 1), put(cb, 8, 2, 1);
  cb[10] = 1, put(cb, 14, 2, 3);  // the mean: -3
  cb[12] = 1, cb[16] = 1;         // level 1: +1, -0, +0
  cb[19] = cb[21] = 1, cb[23] = cb[24] = 1;  // 4 to 7: -1, +1, -0, +0
  cb[28] = 1, cb[35] = 1;         // 8 to 15: +1 (its size the block's last bit), -0, the rest past the end
  chroma_coefficients(cb, c, hdz::kUnit62);
  CHECK(same(0, {-3 * 256, 160, -80, 60, -80, 80, -40, 20}));
  CHECK(same(8, {40, 0, 0, 0, 0, 0, 0, 0}));
  for (int k = 16; k < 64; k++) CHECK(c[k] == 0);
  std::fill(cb, cb + 36, 0);
  put(cb, 5, 3, 1), cb[14] = 1;  // code 0, no colour: 4 to 7 start at bit 10
  chroma_coefficients(cb, c, hdz::kUnit62);
  CHECK(same(0, {0, 0, 0, 0, 80, 20, 20, 20}));
}

// The block format read plainly, bit by bit, with an if wherever it has a condition (block_code.h luma, chroma cut
// whole stretches of the stream at once and have no branch): the reference for the_blocks_numbers.
struct PlainBlock {
  const uint8_t *bits;
  int n;  // the block's bits; every bit past them reads 0
  int bit(int i) const { return i < n ? bits[i] : 0; }
  int num(int a, int w) const {
    int v = 0;
    for (int i = 0; i < w; i++) v = 2 * v + bit(a + i);
    return v;
  }
  // A value: its sign at bit s, its size the w bits from bit at; size x step, a size of 0 standing for zp, or with
  // the sign set for zm (0 and 0 where a 0 is 0); minus that with the sign set.
  int32_t value(int s, int at, int w, int32_t step, int32_t zp, int32_t zm) const {
    const int32_t size = num(at, w);
    int32_t v = size * step;
    if (size == 0) v = bit(s) ? zm : zp;
    return bit(s) ? -v : v;
  }
  // A group from bit p: cnt signs, then cnt sizes, the first half of them a bits wide and the second half b. With
  // no width it is not sent: no bits, its values 0. The next group's place.
  int group(int p, int32_t *out, int cnt, int a, int b, int32_t step, int32_t zp, int32_t zm) const {
    if (a + b == 0) return p;
    int at = p + cnt;
    for (int k = 0; k < cnt; k++) {
      const int w = k < cnt / 2 ? a : b;
      out[k] = value(p + k, at, w, step, zp, zm);
      at += w;
    }
    return at;
  }
};

// A luma block of n bits: its code (LUMA_TAB) and the groups' widths in the first 21 bits; the mean (steps of 1024,
// a 0 is 0) and the three level-1 values (1024; a 0 +384 or -512), their four signs from bit 21; 4 to 7 (2048; +768
// or -1024); 8 to 11 (CFIELD's two widths) and 12 to 15, as 4 to 7 but 4096 a step when they start past bit 64; 16
// to 23 (768, 1536 past bit 48, 3072 past 64; a 0 is 0) and 24 to 31 (768).
static void plain_luma(const uint8_t *bits, int n, int32_t out[64]) {
  std::fill(out, out + 64, 0);
  const PlainBlock x{bits, n};
  const hdz::Lw lw = hdz::LUMA_TAB[size_t(x.num(0, 6))];
  const hdz::Ab w8 = hdz::CFIELD[size_t(x.num(9, 4))];
  const int w4 = x.num(6, 3), w12 = x.num(13, 3), w16 = x.num(16, 3), w24 = x.num(19, 2);
  out[0] = x.value(21, 25, lw.L, hdz::DC_STEP * 8, 0, 0);
  int p = 25 + lw.L;
  for (int k = 0; k < 3; k++, p += lw.w) out[1 + k] = x.value(22 + k, p, lw.w, 1024, 384, 512);
  p = x.group(p, out + 4, 4, w4, w4, 2048, 768, 1024);
  p = x.group(p, out + 8, 4, w8.a, w8.b, p > 64 ? 4096 : 2048, 768, 1024);
  p = x.group(p, out + 12, 4, w12, w12, p > 64 ? 4096 : 2048, 768, 1024);
  p = x.group(p, out + 16, 8, w16, w16, p > 64 ? 3072 : p > 48 ? 1536 : 768, 0, 0);
  x.group(p, out + 24, 8, w24, w24, 768, 0, 0);
}

// A colour block of n bits: its code and widths in the first 10; with code 0 no mean and no level-1 values (nor
// their signs), else the mean (256 a step, a 0 is 0) and the level-1 values (160; +60 or -80), signs from bit 10;
// 4 to 7 (80; +20 or -40) and 8 to 15 (40; a 0 is 0).
static void plain_chroma(const uint8_t *bits, int n, int32_t out[64]) {
  std::fill(out, out + 64, 0);
  const PlainBlock x{bits, n};
  const int code = x.num(0, 5), w4 = x.num(5, 3), w8 = x.num(8, 2);
  int p = 10;
  if (code != 0) {
    const hdz::Lw lw = hdz::LUMA_TAB[size_t(code)];
    out[0] = x.value(10, 14, lw.L, hdz::CDC_STEP * 8, 0, 0);
    p = 14 + lw.L;
    for (int k = 0; k < 3; k++, p += lw.w) out[1 + k] = x.value(11 + k, p, lw.w, 160, 60, 80);
  }
  p = x.group(p, out + 4, 4, w4, w4, 80, 20, 40);
  x.group(p, out + 8, 8, w8, w8, 40, 0, 0);
}

// The numbers the decoder reads out of a block are the plain reading's, for blocks of random bits of each kind of
// unit (their lengths: 76, 80, 88 and 92 luma bits, 32, 36 and 40 colour): every code and width, groups that are not
// sent, that the block's end cuts, that begin past it.
static void the_blocks_numbers() {
  std::vector<hdz::Unit> kinds;  // the modes' kinds of unit, each once
  for (const hdz::Mode *m : hdz::kModes)
    if (std::find(kinds.begin(), kinds.end(), m->unit) == kinds.end()) kinds.push_back(m->unit);
  constexpr int BLOCKS = 50000;
  std::mt19937 rng(3);
  for (const hdz::Unit &kind : kinds) {
    int luma_wrong = 0, chroma_wrong = 0, last = 0, chroma_last = 0;
    int32_t got[64], want[64];
    for (int i = 0; i < BLOCKS; i++) {
      // Random bits in the block, zeros after it. Every third block with few 1s among its first bits: small codes and
      // widths, so that the later groups are reached.
      uint8_t bits[128] = {};
      for (int b = 0; b < 4 * kind.luma; b++) bits[b] = uint8_t(i % 3 == 0 && b < 21 ? rng() % 4 == 0 : rng() & 1);
      luma_coefficients(bits, got, kind);
      plain_luma(bits, 4 * kind.luma, want);
      luma_wrong += !std::equal(got, got + 64, want);
      last += want[31] != 0;
      std::fill(bits + 4 * kind.chroma, bits + 128, 0);
      chroma_coefficients(bits, got, kind);
      plain_chroma(bits, 4 * kind.chroma, want);
      chroma_wrong += !std::equal(got, got + 64, want);
      chroma_last += want[15] != 0;
    }
    if (luma_wrong || chroma_wrong)
      std::fprintf(stderr, "blocks of %d and %d bits: %d luma and %d colour blocks of %d read wrong\n", 4 * kind.luma,
                   4 * kind.chroma, luma_wrong, chroma_wrong, BLOCKS);
    CHECK(luma_wrong == 0);
    CHECK(chroma_wrong == 0);
    CHECK(last > BLOCKS / 1000 && chroma_last > BLOCKS / 1000);  // (the last group is read, to its last number)
  }
}

// A picture's pixels are its blocks' numbers through a plain inverse DCT, worked out in doubles (block_pixels.h's counts
// in 32- or 16-bit floats, and keeps its lines in 16 bits): no level more than 1 off in either arithmetic, in every mode,
// for random blocks whose values stay near a picture's (within 250 levels: 16-bit floats get coarser outside). And it is
// the arithmetic asked for that they come of: the two round differently.
static void the_blocks_pixels() {
  constexpr double kPi = 3.14159265358979323846;
  const auto basis = [](int k, double n) { return std::sqrt(k ? 0.25 : 0.125) * std::cos(kPi * (n + 0.5) * k / 8); };
  const Arithmetic machines = hdz::default_arithmetic();
  std::mt19937 rng(4);
  for (const hdz::Mode *m : hdz::kModes) {
    const hdz::Unit k = m->unit;
    const int units = m->units, w = m->w;
    std::vector<uint8_t> cells(m->row_cells()), rgbx[2];  // [in 32-, in 16-bit floats]
    long seen = 0, off[2] = {}, apart = 0;
    for (int round = 0; round < 4; round++) {
      // each cell's two sign bits, and its two level bits, mostly 0: small codes and widths, and small values
      for (uint8_t &c : cells) c = uint8_t((rng() % 4 == 0) | (rng() % 4 == 0) << 1 | (rng() % 3 == 0) << 2 | (rng() % 3 == 0) << 3);
      for (const Arithmetic a : {Arithmetic::Float, Arithmetic::Half}) {
        hdz::set_default_arithmetic(a);  // (Half only where the machine has it: hdz::has_half)
        rgbx[a == Arithmetic::Half].resize(size_t(w) * 8 * 4);
        hdz::decode_rows(*m, cells.data(), cells.size(), rgbx[a == Arithmetic::Half].data(), 0, 1);
      }
      for (size_t i = 0; i < rgbx[0].size(); i++) apart += rgbx[0][i] != rgbx[1][i];
      for (int u = 0; u < units; u++) {
        double v[3][8][16] = {};  // brightness - 128, Cb, Cr
        for (int b = 0; b < 4; b++) {
          const bool colour = b >= 2;
          const int n = k.block(b);
          const uint8_t *c = &cells[size_t(u) * k.cells() + k.block_at(b)];
          uint8_t bits[128] = {};
          for (int i = 0; i < n; i++)
            for (int j = 0; j < 4; j++) bits[(j / 2) * 2 * n + 2 * i + j % 2] = c[i] >> j & 1;
          int32_t co[64];
          colour ? plain_chroma(bits, 4 * n, co) : plain_luma(bits, 4 * n, co);
          for (int z = 0; z < 32; z++)
            for (int y = 0; y < 8; y++)
              for (int x = 0; x < (colour ? 16 : 8); x++)
                v[colour ? b - 1 : 0][y][x + (colour ? 0 : 8 * b)] += co[z] * (colour ? 127.0 / 1920 : 128.0 / 24576) *
                    basis(hdz::ZIGZAG[z].v, y) * basis(hdz::ZIGZAG[z].u, colour ? (x - 0.5) / 2 : x);
        }
        for (int y = 0; y < 8; y++)
          for (int x = 0; x < 16; x++) {
            const double L = v[0][y][x], cb = v[1][y][x], cr = v[2][y][x];
            if (std::max({std::fabs(L), std::fabs(cb), std::fabs(cr)}) > 250) continue;
            const double want[3] = {L + 128 + 1.402 * cr, L + 128 - 0.344 * cb - 0.714 * cr, L + 128 + 1.772 * cb};
            seen += 3;
            for (int i = 0; i < 3; i++)
              for (int a = 0; a < 2; a++) {
                const int got = rgbx[a][(size_t(y) * w + 16 * u + x) * 4 + i];
                off[a] += std::abs(got - int(std::clamp(want[i], 0.0, 255.0))) > 1;
              }
          }
      }
    }
    if (g_verbose || off[0] || off[1])
      std::printf("%s: of %ld levels %ld in 32-bit floats and %ld in 16-bit are more than 1 off; %ld are not the same in both\n",
                  m->name, seen, off[0], off[1], apart);
    CHECK(seen > 50000 && off[0] == 0 && off[1] == 0);
    CHECK((apart > 0) == hdz::has_half());
  }
  hdz::set_default_arithmetic(machines);
}

int main(int argc, char **argv) {
  g_verbose = argc > 1 && std::strcmp(argv[1], "-v") == 0;
  the_block_values();
  the_blocks_numbers();
  the_blocks_pixels();
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
