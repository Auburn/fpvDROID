#include "blocks.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <functional>

#include "hdz.h"
#include "frontend.h"
#include "tables.h"
#include "vec.h"

namespace hdz {

namespace {

// A block's stream bits packed into one word, the first bit at the top; reads past the end are 0 (thumb pads with
// zeros where it indexes past the end). Positions stay under 128.
struct Bits {
  unsigned __int128 x;
  int n;
  uint64_t from(int p) const { return uint64_t((x << (p & 127)) >> 64); }  // the 64 bits from p, the first at the top
  int at(int i) const { return int(x >> (127 - i)) & 1; }
  int num(int a, int w) const { return int(from(a) >> 1 >> (63 - w)); }  // w bits from a, first bit most significant
};

// Stream bits given one per byte (the tests' and the tool's entry points).
Bits pack(const uint8_t *bits, int n) {
  unsigned __int128 x = 0;
  for (int i = 0; i < n; i++) x = x << 1 | (bits[i] & 1);
  return {x << (128 - n), n};
}

// Eight cells, loaded as one word -> their 16 sign bits (per cell I then Q, the first cell at the top) and, 16 bits
// higher, their 16 inner/outer bits the same way: each byte's two bits moved together in three halvings.
inline uint64_t gather8(uint64_t w) {
  w = __builtin_bswap64(w);  // (little-endian) the first cell at the top
  w = (w & 0x0505050505050505u) << 1 | (w >> 1 & 0x0505050505050505u);  // I before Q, inner before outer
  const auto halve = [](uint64_t t) {
    t = (t | t >> 6) & 0x000f000f000f000fu;
    t = (t | t >> 12) & 0x000000ff000000ffu;
    return (t | t >> 24) & 0xffff;
  };
  return halve(w & 0x0303030303030303u) | halve(w >> 2 & 0x0303030303030303u) << 16;
}

// The stream bits of a block of N cells (luma 22, chroma 9; 1080p30: 19 and 8), as unit_bits orders them: the sign
// bits cell by cell, then the inner/outer bits the same way. Eight cells at a time; the last eight overlap the ones
// before. NB: how many the parse reads, zeros past the cells' 4 N (mode.h Unit: 960x720p60's blocks of 20 and 8
// cells are read as 88 and 36 bits, as 720p60's of 22 and 9: kepyur's bd401c4). `of`: what of each eight cells (as
// loaded) is gathered: the cells themselves, for their stream bits, or their doubts (doubts8).
template <int N, int NB = 4 * N, class Of = std::identity>
inline Bits block_bits(const uint8_t *cells, Of of = {}) {
  static_assert(NB >= 4 * N && NB < 128, "positions stay under 128");
  static_assert(N >= 8 && N <= 32, "a block's sign bits fit one word");
  const auto gather = [&](int c) {  // the eight cells from cell c
    uint64_t w;
    __builtin_memcpy(&w, cells + c, 8);
    return gather8(of(w));
  };
  uint64_t s = 0, m = 0;
  for (int c = 0; c + 8 <= N; c += 8) {
    const uint64_t g = gather(c);
    s = s << 16 | (g & 0xffff), m = m << 16 | g >> 16;
  }
  if constexpr (N % 8 != 0) {
    constexpr int r = 2 * (N % 8);  // the bits of the cells left
    constexpr uint64_t mask = (uint64_t(1) << r) - 1;
    const uint64_t g = gather(N - 8);
    s = s << r | (g & mask), m = m << r | (g >> 16 & mask);
  }
  return {(static_cast<unsigned __int128>(s) << 2 * N | m) << (128 - 4 * N), NB};
}

// Eight cells' doubts (frontend.h kSignDoubt, kLevelDoubt) as cells whose four stream bits are doubted or not: both
// bits of a pair, a cell's two sign bits or its two level bits, where the less sure of them is in doubt. block_bits of
// these is a block's doubted bits, laid out as its stream bits.
constexpr auto doubts8 = [](uint64_t w) {
  constexpr uint64_t ONE = 0x0101010101010101u;
  static_assert(kSignDoubt == 0x10 && kLevelDoubt == 0x20, "a cell's doubts are bits 4 and 5");
  return (w >> 4 & ONE) * 3 | (w >> 5 & ONE) * 12;
};

// Whether any of n cells is doubted.
inline bool any_doubted(const uint8_t *cells, int n) {
  uint8_t all = 0;
  for (int c = 0; c < n; c++) all |= cells[c];
  return all & (kSignDoubt | kLevelDoubt);
}

// The chance a doubted bit is wrong, as the damage counts it (the best fit to the recordings' flashes: the less sure bit
// of the pair has a chance of 1 in 21 or more, the other one less).
constexpr float P_DOUBTED = 0.2f;

// What a block's doubted bits would do to it if wrong (blocks.h Hide), added up as the parse reads the block's values
// (luma, chroma, group: each tells its values to it), in the coefficients' units: a value's sign bit moves it by twice
// its size, a bit of its size by its place's worth, a bit of a value the block does not read by nothing.
struct Damage {
  Bits doubt;       // the block's doubted bits, laid out as its stream bits
  int32_t sum = 0;  // of its values' doubted bits
  template <int N, int NB>
  static Damage of(const uint8_t *cells) { return {block_bits<N, NB>(cells, doubts8)}; }
  // A value of `step` a unit, read or not. sign: whether its sign bit is doubted; twice: twice its size; size: its
  // size's doubted bits, as the number they are in it.
  void add(bool read, int32_t sign, int32_t twice, int32_t size, int32_t step) {
    sum += int32_t(read) * (sign * twice + size) * step;
  }
  // The same of a value whose sign is the block's bit `sign` and whose size is the w bits from `at`.
  void value(bool read, int sign, int32_t twice, int at, int w, int32_t step) {
    add(read, doubt.at(sign), twice, doubt.num(at, w), step);
  }
  uint64_t from(int p) const { return doubt.from(p); }  // (group cuts its doubts out of the block as it cuts its bits)
  // The damage expected, as the RMS change of the block's pixels in levels. rms: that of one unit of a coefficient.
  // header: what a wrong bit of the block's header does on average, bit by bit (the block's first H bits: the code and
  // the groups' widths, which move every field after them). Each doubted bit at the chance P_DOUBTED.
  template <int H>
  float levels(float rms, const float (&header)[H]) const {
    float h = 0;
    for (uint32_t b = uint32_t(doubt.x >> (128 - H)); b;) {
      const int t = 31 - __builtin_clz(b);  // the header's bit H - 1 - t
      h += header[H - 1 - t];
      b ^= 1u << t;
    }
    return P_DOUBTED * (float(sum) * rms + h);
  }
};
// The parse of a block with nothing in doubt (or with no Hide): nothing is counted, and none of it is in the code.
struct NoDamage {
  template <int N, int NB>
  static NoDamage of(const uint8_t *) { return {}; }
  void add(bool, int32_t, int32_t, int32_t, int32_t) {}
  void value(bool, int, int32_t, int, int, int32_t) {}
  uint64_t from(int) const { return 0; }
  template <int H>
  float levels(float, const float (&)[H]) const { return 0; }
};

// Damage::levels' header: RMS levels, measured on rec-134602, each bit flipped in its blocks in turn.
constexpr float LUMA_HEADER[21] = {68.0f, 61.3f, 48.8f, 37.3f, 35.0f, 26.6f, 86.1f, 31.0f, 19.7f, 14.6f, 10.0f,
                                   12.6f, 13.7f, 43.0f, 9.6f,  7.4f,  19.2f, 5.5f,  4.6f,  1.4f,  1.5f};
constexpr float CHROMA_HEADER[10] = {54.2f, 40.7f, 27.6f, 19.4f, 18.0f, 70.1f, 14.4f, 10.9f, 1.0f, 0.9f};
// A coefficient -> levels, as the inverse DCT scales it (thumb's). The RMS change of a block's pixels for one unit of
// a coefficient is an eighth of it (the inverse DCT is orthonormal).
constexpr float LUMA_SCALE = 128.0f / 24576, CHROMA_SCALE = 127.0f / 1920;

// thumb._groups for one block: cnt sign bits then cnt magnitudes of width v, value sign * magnitude * step, a
// magnitude cut by the end of the stream is 0, the group is skipped if its signs do not fit, and a width of 0 means
// no group. Returns the next p. A group is at most 64 bits (8 values of 7), cut out of the stream once; no
// branches, because which groups a block has and how wide is as good as random (mispredicted branches were a
// quarter of the block decoder's time).
// dmg: each value is told to it (Damage, or NoDamage; of a group not there the sizes are 0, and so what it counts).
template <class D>
inline int group(const Bits &x, int p, int32_t *out, int first, int cnt, int v, int32_t step, D &dmg) {
  const uint64_t g = x.from(p), dg = dmg.from(p);
  const bool fits = p + cnt <= x.n;
  for (int k = 0; k < cnt; k++) {
    const int a = cnt + k * v;  // of this magnitude, within the group
    const int32_t mag = int32_t((g << a) >> 1 >> (63 - v));
    const bool read = fits && p + a + v <= x.n;
    out[first + k] = read ? ((g >> (63 - k) & 1) ? -mag : mag) * step : 0;
    dmg.add(read, int32_t(dg >> (63 - k) & 1), 2 * mag, int32_t((dg << a) >> 1 >> (63 - v)), step);
  }
  return v ? p + cnt + cnt * v : p;
}

// thumb's orthonormal 8-point DCT basis: d[k][n]; d2, the same patterns at the luma's width for the colour (its 8
// samples a row span 16 pixels): each pixel's value at its place, sample n's centre lying between pixels 2n and 2n + 1,
// so the colour runs smoothly across a unit (kepyur's, and thumb's, had every value twice). How the goggles widen the
// colour their DVR cannot show (its own colour coding wipes out detail that fine), so this is the way that looks
// best; it costs nothing (the same table, other values). at[v][u]: the zigzag place of vertical frequency v,
// horizontal u.
struct Dct {
  float d[8][8], d2[8][16];
  uint8_t at[8][8];
  Dct() {
    const auto basis = [](int k, double n) {  // pattern k at sample place n
      return float(std::sqrt(2.0 / 8) * std::cos(M_PI * (n + 0.5) * k / 8) / (k ? 1 : std::sqrt(2.0)));
    };
    for (int k = 0; k < 8; k++) {
      for (int n = 0; n < 8; n++) d[k][n] = basis(k, n);
      for (int m = 0; m < 16; m++) d2[k][m] = basis(k, (m - 0.5) / 2);
    }
    for (int k = 0; k < 64; k++) at[ZIGZAG[k].v][ZIGZAG[k].u] = uint8_t(k);
  }
};

const Dct DCT;

// thumb._idct of a block's first SENT zigzag coefficients (all it can carry) x scale, to 8 lines of WD values,
// `stride` apart: WD = 8, or 16 for the colour at the luma's width (Dct d2). The coefficients sit in a corner of the
// block: horizontal + vertical frequency <= DIAG, vertical <= VMAX. Along the lines first (per vertical frequency the
// sum of its coefficients' patterns, WD values), then down: line i and line 7 - i are the even vertical frequencies'
// sum plus and minus the odd ones'. Every place of the corner is done, zero or not: about 12 (luma) and 5 (chroma)
// coefficients are nonzero, but skipping the rest costs more in mispredicted branches than doing it. Always inlined:
// with two kinds of unit (rows_of) clang left it a function, its stride no longer a constant, a tenth slower.
template <int WD, int SENT, int DIAG, int VMAX>
[[gnu::always_inline]] inline void idct(const int32_t *coef, float scale, float *o, ptrdiff_t stride) {
  constexpr int NV = WD / 4;
  const float *h = WD == 8 ? &DCT.d[0][0] : &DCT.d2[0][0];
  float c[64];
  for (int k = 0; k < SENT; k++) c[k] = float(coef[k]) * scale;
  for (int k = SENT; k < 64; k++) c[k] = 0;  // places of the corner past the last coefficient sent
  f4 sum[VMAX + 1][NV];
  for (int v = 0; v <= VMAX; v++)
    for (int n = 0; n < NV; n++) {
      f4 acc = load4(h + 4 * n) * c[DCT.at[v][0]];
      for (int u = 1; u + v <= DIAG; u++) acc += load4(h + u * WD + 4 * n) * c[DCT.at[v][u]];
      sum[v][n] = acc;
    }
  for (int i = 0; i < 4; i++)
    for (int n = 0; n < NV; n++) {
      f4 even = sum[0][n] * DCT.d[0][i], odd = sum[1][n] * DCT.d[1][i];
      for (int v = 2; v <= VMAX; v += 2) even += sum[v][n] * DCT.d[v][i];
      for (int v = 3; v <= VMAX; v += 2) odd += sum[v][n] * DCT.d[v][i];
      const f4 top = even + odd, bottom = even - odd;  // d[v][7 - i] = d[v][i], negated for odd v
      __builtin_memcpy(o + i * stride + 4 * n, &top, sizeof top);
      __builtin_memcpy(o + (7 - i) * stride + 4 * n, &bottom, sizeof bottom);
    }
}

uint8_t clip(float v) { return uint8_t(std::clamp(v, 0.0f, 255.0f)); }  // then truncated, like astype(uint8)

}  // namespace

void unit_bits(const uint8_t *cells, uint8_t luma[2][88], uint8_t chroma[2][36]) {
  for (int j = 0; j < 2; j++)
    for (int c = 0; c < 22; c++) {
      uint8_t v = cells[22 * j + c];
      luma[j][2 * c] = v & 1, luma[j][2 * c + 1] = v >> 1 & 1;
      luma[j][44 + 2 * c] = v >> 2 & 1, luma[j][45 + 2 * c] = v >> 3 & 1;
    }
  for (int h = 0; h < 2; h++)
    for (int c = 0; c < 9; c++) {
      uint8_t v = cells[44 + 9 * h + c];
      chroma[h][2 * c] = v & 1, chroma[h][2 * c + 1] = v >> 1 & 1;
      chroma[h][18 + 2 * c] = v >> 2 & 1, chroma[h][19 + 2 * c] = v >> 3 & 1;
    }
}

namespace {

// The step of the luma's zigzag coefficients 8 to 31: 2867, 0.7 of kepyur's (tables STEPS, 4096). What the VTX's
// step is there the goggles' DVR cannot tell: its HEVC (QP 34-39) keeps no lattice that fine, as pictures put on
// kepyur's steps and through an HEVC at that QP show. So the decoder takes the step that looks best (the app's
// recordings of a real VTX, 2026-12-06, compared at 1, 0.7 and 0.5 of kepyur's): on kepyur's the blocks carry a woven
// ripple, across ground and leaves and in the sky between branches; 0.7 calms it and keeps the texture, 0.5 is too
// smooth. Edges and branches stay either way (they are in the lower coefficients).
constexpr int32_t HIGH_STEP = 2867;

// The coefficients a block of NB bits can carry (x.n == NB: 88 luma and 36 chroma, 1080p30's 76 and 32, 540p90's 92
// and 40), zigzag order: 32 (luma) and 16 (chroma), 0 where not sent or not read. A value that would run past the
// block's end is 0, as group has it. dmg: each value is told to it (Damage, or NoDamage).
template <int NB, class D>
void luma(const Bits &x, int32_t out[32], D &dmg) {
  std::memset(out, 0, 32 * sizeof(int32_t));
  const Lw lw = LUMA_TAB[x.num(0, 6)];
  int p = 99;  // thumb: a code not in the table reads nothing
  if (lw.L >= 0) {
    out[0] = (x.at(21) ? -1 : 1) * x.num(25, lw.L) * DC_STEP * 8;
    dmg.value(true, 21, 2 * x.num(25, lw.L), 25, lw.L, DC_STEP * 8);
    for (int k = 0; k < 3; k++) {  // the level-1 values: an odd number of half steps
      const int at = 25 + lw.L + k * lw.w, odd = 2 * x.num(at, lw.w) + 1;
      out[1 + k] = (x.at(22 + k) ? -1 : 1) * odd * (STEP1 / 2);
      dmg.value(true, 22 + k, odd, at, lw.w, STEP1);
    }
    p = 25 + lw.L + 3 * lw.w;
  }
  p = group(x, p, out, 4, 4, x.num(6, 3), STEPS[4], dmg);
  int nxt = 99;
  const Ab ab = CFIELD[x.num(9, 4)];
  if (ab.a >= 0 && p < NB) {
    const int a = ab.a, b = ab.b;
    nxt = p + (a + b ? 4 + 2 * a + 2 * b : 0);
    const int off[4] = {0, a, 2 * a, 2 * a + b}, wd[4] = {a, a, b, b};
    for (int k = 0; a + b && k < 4; k++) {
      const int s = p + 4 + off[k];
      const bool read = s + wd[k] <= NB;
      out[8 + k] = read ? (x.at(p + k) ? -1 : 1) * x.num(s, wd[k]) * HIGH_STEP : 0;
      dmg.value(read, p + k, 2 * x.num(s, wd[k]), s, wd[k], HIGH_STEP);
    }
  }
  nxt = group(x, nxt, out, 12, 4, x.num(13, 3), HIGH_STEP, dmg);
  nxt = group(x, nxt, out, 16, 8, x.num(16, 3), HIGH_STEP, dmg);
  group(x, nxt, out, 24, 8, x.num(19, 2), HIGH_STEP, dmg);
}

template <int NB, class D>
void chroma(const Bits &x, int32_t out[16], D &dmg) {
  std::memset(out, 0, 16 * sizeof(int32_t));
  const int code = x.num(0, 5);
  const Lw lw = LUMA_TAB[code];  // codes 0..31 are all in the table
  int p = 10;                    // code 0 (no colour) has no sign bits
  if (code != 0) {
    out[0] = (x.at(10) ? -1 : 1) * x.num(14, lw.L) * CDC_STEP * 8;
    dmg.value(true, 10, 2 * x.num(14, lw.L), 14, lw.L, CDC_STEP * 8);
    for (int k = 0; k < 3; k++) {
      const int at = 14 + lw.L + k * lw.w, odd = 2 * x.num(at, lw.w) + 1;
      const bool read = at + lw.w <= NB;
      if (read) out[1 + k] = (x.at(11 + k) ? -1 : 1) * odd * (CSTEP1 / 2);
      dmg.value(read, 11 + k, odd, at, lw.w, CSTEP1);
    }
    p = 14 + lw.L + 3 * lw.w;
  }
  p = group(x, p, out, 4, 4, x.num(5, 3), CSTEP2, dmg);
  group(x, p, out, 8, 8, x.num(8, 2), CSTEP2, dmg);
}

}  // namespace

void luma_coefficients(const uint8_t bits[88], int32_t out[64]) {
  std::memset(out, 0, 64 * sizeof(int32_t));
  NoDamage none;
  luma<88>(pack(bits, 88), out, none);
}

void chroma_coefficients(const uint8_t bits[36], int32_t out[64]) {
  std::memset(out, 0, 64 * sizeof(int32_t));
  NoDamage none;
  chroma<36>(pack(bits, 36), out, none);
}

void decode_frame(const Mode &mode, const uint8_t *cells, size_t n_cells, uint8_t *rgbx, Profile *prof,
                  const Hide *hide) {
  decode_rows(mode, cells, n_cells, rgbx, 0, mode.rows, prof, hide);
}

namespace {

// The widest picture of the modes with units of kind K.
template <Unit K>
constexpr int widest() {
  int w = 0;
  for (const Mode *m : kModes)
    if (m->unit == K) w = std::max(w, m->w);
  return w;
}

// One unit's blocks to its picture row's lines (y, cb, cr: the unit's first column of the row's first line; the lines
// are W apart): two luma blocks, then its chroma halves (720p60: cells 0-21 and 22-43, Cb 44-52, Cr 53-61). e: the
// damage expected of each of its two 8 x 8 blocks, as D counts it: of the luma block's doubted bits and of the unit's
// colour's, which covers both.
template <Unit K, class D>
[[gnu::always_inline]] inline void unit_of(const uint8_t *unit, float *y, float *cb, float *cr, float e[2]) {
  constexpr int LC = K.luma, CC = K.chroma, LB = K.luma_bits, CB = K.chroma_bits, W = widest<K>();
  int32_t coef[32];
  float el[2], ec[2];
  for (int j = 0; j < 2; j++) {
    const uint8_t *lu = unit + LC * j, *ch = unit + 2 * LC + CC * j;
    D dl = D::template of<LC, LB>(lu), dc = D::template of<CC, CB>(ch);
    luma<LB>(block_bits<LC, LB>(lu), coef, dl);
    idct<8, 32, 7, 6>(coef, LUMA_SCALE, y + 8 * j, W);
    chroma<CB>(block_bits<CC, CB>(ch), coef, dc);
    idct<16, 16, 5, 4>(coef, CHROMA_SCALE, j ? cr : cb, W);
    el[j] = dl.levels(LUMA_SCALE / 8, LUMA_HEADER), ec[j] = dc.levels(CHROMA_SCALE / 8, CHROMA_HEADER);
  }
  for (int j = 0; j < 2; j++) e[j] = el[j] + ec[0] + ec[1];
}

// decode_rows for one kind of unit (mode.h Unit), with a Hide (HIDE) or without. The blocks' lengths are constants,
// and so is how far apart a row's lines are kept (W): with the lines a mode's width apart, a variable, 720p60 took a
// tenth longer. So is HIDE, so that without a Hide the code is what it was before there was one: as one function for
// both, clang's fast-math gave 1080p30's pictures a level's difference here and there.
template <Unit K, bool HIDE>
void rows(const Mode &mode, const uint8_t *cells, size_t n_cells, uint8_t *rgbx, int row0, int row1, Profile *prof,
          const Hide *hide) {
  constexpr int U = K.cells(), W = widest<K>();
  n_cells = std::min(n_cells, mode.stream());
  const int units = mode.units, w = mode.w, blocks = w / 8;
  uint8_t pad[U];
  // one picture row of 8 lines (the first w columns of each); the colour at the luma's width (Dct d2)
  float Y[8][W], Cb[8][W], Cr[8][W];
  const auto now = [] { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
  for (int r = row0; r < row1; r++) {
    const double t0 = prof ? now() : 0;
    uint8_t *const held = HIDE ? hide->held + size_t(r) * blocks : nullptr;  // the row's blocks
    for (int u = 0; u < units; u++) {
      const size_t at = (size_t(r) * units + u) * U;
      const uint8_t *unit = cells + at;
      if (at + U > n_cells) {  // the stream ends inside or before this unit: zero bits (HIDE: doubted, they never came)
        std::memset(pad, HIDE ? kSignDoubt | kLevelDoubt : 0, U);
        if (at < n_cells) std::memcpy(pad, cells + at, n_cells - at);
        unit = pad;
      }
      float *const y = &Y[0][u * 16], *const cb = &Cb[0][u * 16], *const cr = &Cr[0][u * 16];
      float e[2];  // (the damage is counted where a cell of the unit is doubted: on a clean signal, nowhere)
      if (HIDE && any_doubted(unit, U)) unit_of<K, Damage>(unit, y, cb, cr, e);
      else unit_of<K, NoDamage>(unit, y, cb, cr, e);
      for (int j = 0; HIDE && j < 2; j++) {  // kept for one frame more, or shown
        uint8_t &h = held[2 * u + j];
        h = h < kHideFrames && e[j] > hide->limit ? h + 1 : 0;
      }
    }
    const double t1 = prof ? now() : 0;
    for (int b = 0, end; b < blocks; b = end + 1) {  // the blocks shown, run by run: all but those kept (block `end`)
      for (end = b; end < blocks && !(HIDE && held[end]);) end++;
      for (int i = 0; i < 8; i++) {
        uint8_t *p = rgbx + (size_t(r) * 8 + i) * w * 4;
        for (int x = 8 * b; x < 8 * end; x++) {
          const float L = 128 + Y[i][x], cb = Cb[i][x], cr = Cr[i][x];  // three straight arrays: the loop vectorises
          const uint32_t px = uint32_t(clip(L + 1.402f * cr)) | uint32_t(clip(L - 0.344f * cb - 0.714f * cr)) << 8 |
                              uint32_t(clip(L + 1.772f * cb)) << 16 | 0xffu << 24;
          // R, G, B, 255 in memory order (little-endian). The builtin, not std::memcpy: Android builds define
          // _FORTIFY_SOURCE, whose checked memcpy keeps this loop scalar (3 x slower)
          __builtin_memcpy(p + 4 * x, &px, 4);
        }
      }
    }
    if (prof) prof->blocks += t1 - t0, prof->colour += now() - t1;
  }
}

template <Unit K>
void rows_of(const Mode &mode, const uint8_t *cells, size_t n_cells, uint8_t *rgbx, int row0, int row1, Profile *prof,
             const Hide *hide) {
  if (hide) rows<K, true>(mode, cells, n_cells, rgbx, row0, row1, prof, hide);
  else rows<K, false>(mode, cells, n_cells, rgbx, row0, row1, prof, nullptr);
}

static_assert(std::all_of(std::begin(kModes), std::end(kModes),
                          [](const Mode *m) {
                            return m->unit == kUnit62 || m->unit == kUnit54 || m->unit == kUnit56 || m->unit == kUnit66;
                          }),
              "decode_rows has every mode's kind of unit");

}  // namespace

void decode_rows(const Mode &mode, const uint8_t *cells, size_t n_cells, uint8_t *rgbx, int row0, int row1,
                 Profile *prof, const Hide *hide) {
  if (mode.unit == kUnit62) rows_of<kUnit62>(mode, cells, n_cells, rgbx, row0, row1, prof, hide);
  else if (mode.unit == kUnit54) rows_of<kUnit54>(mode, cells, n_cells, rgbx, row0, row1, prof, hide);
  else if (mode.unit == kUnit56) rows_of<kUnit56>(mode, cells, n_cells, rgbx, row0, row1, prof, hide);
  else rows_of<kUnit66>(mode, cells, n_cells, rgbx, row0, row1, prof, hide);
}

}  // namespace hdz
