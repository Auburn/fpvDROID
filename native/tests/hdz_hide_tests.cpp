// kp_hdz_hide_tests: HDZero's blocks received badly, hidden (dsp/hdz/blocks.h Hide), on the synthetic transmitter
// (tools/hdz_tx.h) (ctest: "hdz_hide"): which blocks the block decoder reads again or keeps and for how long, what a
// doubted bit counts, the cells' doubts as the front end gives them, a clean signal's pictures left as they are and a
// weak one's put right, and the pictures in strips the whole frames' through fades.
//
//   kp_hdz_hide_tests          every case; exits 1 if any fails
//   kp_hdz_hide_tests -v       ... with each run's numbers
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

#include "blocks.h"
#include "doubt.h"
#include "frontend.h"
#include "hdz.h"
#include "hdz_tests.h"
#include "hdz_tx.h"

// A picture of mode m whose blocks join up: its brightness and colours run slowly across it, `up` levels higher.
static hdztx::Picture slope(const hdz::Mode &m, float up = 0) {
  static hdztx::Picture p;
  for (int r = 0; r < m.rows; r++) {
    for (int x = 0; x < m.w / 8; x++) p.y[r][x] = 60 + up + 40.f * float(x) / float(m.w / 8) + 40.f * float(r) / float(m.rows);
    for (int u = 0; u < m.units; u++) p.cb[r][u] = 20 + up / 2 + 20.f * float(u) / float(m.units), p.cr[r][u] = -20 - up / 2 - 20.f * float(r) / float(m.rows);
  }
  return p;
}

// A mode's pictures through decode_frame with one Hide, and one block's cells in a stream: block b of unit u in row r (0
// and 1 the luma's, 2 Cb, 3 Cr).
struct Hiding {
  const hdz::Mode &m;
  hdz::HideState state = {};
  hdz::HideCount count = {};
  std::vector<uint8_t> out = std::vector<uint8_t>(size_t(m.w) * m.h * 4);
  const std::vector<uint8_t> &show(const std::vector<uint8_t> &cells, size_t n) {
    hdz::Hide hide = state.from(m, 0, m.rows);
    count.blocks = count.bad = 0, hide.count = &count;
    hdz::decode_frame(m, cells.data(), n, out.data(), nullptr, &hide);
    return out;
  }
  const std::vector<uint8_t> &show(const std::vector<uint8_t> &cells) { return show(cells, cells.size()); }
};
struct Where {
  int r, u, b;
};
static uint8_t *block_of(std::vector<uint8_t> &cells, const hdz::Mode &m, Where at) {
  return &cells[(size_t(at.r) * m.units + at.u) * m.unit.cells() + m.unit.block_at(at.b)];
}
// Stream bit i of a block of n cells: the cell it is in, and its place there.
struct Bit {
  int cell;
  uint8_t mask;
  Bit(int i, int n) : cell(i % (2 * n) / 2), mask(uint8_t(1 << ((i >= 2 * n) * 2 + i % 2))) {}
};
// A stream's picture with nothing hidden; and whether two pictures are the same (a level apart at most: a block drawn by
// itself and one drawn in its row may round differently, -ffast-math).
static std::vector<uint8_t> plain(const hdz::Mode &m, const std::vector<uint8_t> &cells) {
  std::vector<uint8_t> px(size_t(m.w) * m.h * 4);
  hdz::decode_frame(m, cells.data(), cells.size(), px.data());
  return px;
}
static bool same(const std::vector<uint8_t> &x, const std::vector<uint8_t> &y) {
  return std::equal(x.begin(), x.end(), y.begin(), y.end(), [](uint8_t a, uint8_t b) { return std::abs(a - b) <= 1; });
}

// A block with one wrong bit (blocks.h Hide), in every mode: where that bit is in doubt the block is read as it was
// sent, with no picture before it and wherever in the picture it lies (its corners, the rows either side of a boundary
// of those judged together, all four blocks of a unit), unless it fits as it is: a wrong block that is hardly to be seen
// (under 30 levels off). Where no bit of it is in doubt it stays as it came; and so does a right
// block with a bit in doubt. Every bit of a flat block's that matters (hdz_tx.h luma_bits, chroma_bits) in turn: its
// code, its mean's sign and size.
static void one_wrong_bit() {
  for (const hdz::Mode *mp : hdz::kModes) {
    const hdz::Mode &m = *mp;
    std::vector<uint8_t> sent;
    hdztx::encode(slope(m), m, sent);
    const std::vector<uint8_t> clean = plain(m, sent);
    int tried = 0, mended = 0, left = 0, harmed = 0, counted = 0, passed = 0;
    const int R = m.rows - 1, U = m.units - 1;
    for (const Where at : {Where{4, 7, 0}, {4, 7, 1}, {4, 7, 2}, {4, 7, 3}, {0, 0, 0}, {0, U, 1}, {R, 0, 0}, {R, U, 1}, {0, 0, 2}, {R, U, 3},
                           {hdz::kHideRows - 1, 5, 0}, {hdz::kHideRows, 5, 1}, {hdz::kHideRows, 5, 3}}) {
      const int n = m.unit.block(at.b);
      const std::vector<int> bits = at.b < 2 ? std::vector<int>{0, 1, 2, 3, 21, 25, 26, 27} : std::vector<int>{0, 1, 2, 10, 14, 15};
      for (const int i : bits) {
        const Bit bit(i, n);
        std::vector<uint8_t> cells = sent;
        uint8_t *const block = block_of(cells, m, at);
        block[bit.cell] |= uint8_t(bit.mask << hdz::kDoubtShift);
        harmed += !same(Hiding{m}.show(cells), clean);  // (that doubt alone, the bit right)
        block[bit.cell] ^= bit.mask;
        const std::vector<uint8_t> wrong = plain(m, cells);
        if (same(wrong, clean)) continue;  // (a bit this block does not read)
        int most = 0;  // levels off in the block
        for (size_t i = 0; i < wrong.size(); i++) most = std::max(most, std::abs(wrong[i] - clean[i]));
        tried++;
        Hiding h{m};
        const bool good = same(h.show(cells), clean);
        mended += good, passed += !good && most < 30 * (at.b < 2 ? 1 : 1.8);  // (a colour's step in R or B)
        if (g_verbose && !good) std::printf("  block %d of unit %d, row %d, bit %d: %d levels off, left\n", at.b, at.u, at.r, i, most);
        counted += h.count.bad == uint64_t(good) && h.count.blocks == uint64_t(m.rows) * m.units * 4;
        block[bit.cell] &= hdz::kCellBits;
        left += same(Hiding{m}.show(cells), wrong);
      }
    }
    if (g_verbose)
      std::printf("one wrong bit, %s: %d tried, %d mended, %d hardly to be seen (%d counted right), %d left without a doubt; %d right ones changed\n",
                  m.name, tried, mended, passed, counted, left, harmed);
    CHECK(mended > tried / 2 && mended + passed == tried && counted == tried && left == tried && harmed == 0);
  }
}

// The block before (blocks.h Hide), in every mode. A block with every bit in doubt is shown as it was last shown for
// kHideFrames pictures in a row, then as it comes; with no picture before it, or no bit of it in doubt, as it comes at
// once. Cells past the end of the stream are such blocks. Each is counted, shown or not. And a block that only half
// fits is kept or not by how much of it is in doubt: 24 levels off its neighbours, the one before it 14 off: with its
// mean's low bits alone in doubt it stays, with all its sign bits the other is shown. Three rows of blocks at random, a
// bit in five of them in doubt, are garbage to each other: most of them are the picture before's, those too that by
// themselves would be shown as they came.
static void the_block_before() {
  std::mt19937 rng(2);
  for (const hdz::Mode *mp : hdz::kModes) {
    const hdz::Mode &m = *mp;
    std::vector<uint8_t> a, b, c;
    hdztx::encode(slope(m), m, a);
    hdztx::encode(slope(m, 2), m, b);
    const std::vector<uint8_t> A = plain(m, a);
    // b with noise in place of one block of each kind, far from each other, and those blocks' bits in doubt
    const std::vector<Where> noisy = {{3, 4, 0}, {13, 9, 1}, {23, 14, 2}, {33, 19, 3}};
    const auto noise = [&](bool doubt) {
      std::vector<uint8_t> cells = b;
      for (const Where &at : noisy) {
        uint8_t *const block = block_of(cells, m, at);
        for (int k = 0; k < m.unit.block(at.b); k++) block[k] = uint8_t(rng() & hdz::kCellBits) | (doubt ? hdz::kAllDoubts : 0);
      }
      return cells;
    };
    std::vector<uint8_t> kept = b;  // b with a's blocks there
    for (const Where &at : noisy) std::copy_n(block_of(a, m, at), m.unit.block(at.b), block_of(kept, m, at));
    const std::vector<uint8_t> K = plain(m, kept);
    Hiding h{m};
    c = noise(true);
    CHECK(same(h.show(c), plain(m, c)) && h.count.bad == noisy.size());  // no picture before it
    CHECK(same(h.show(a), A) && h.count.bad == 0);
    for (int k = 1; k <= hdz::kHideFrames; k++) CHECK(same(h.show(noise(true)), K) && h.count.bad == noisy.size());
    c = noise(true);
    CHECK(same(h.show(c), plain(m, c)) && h.count.bad == noisy.size());
    CHECK(same(h.show(a), A));
    c = noise(false);
    CHECK(same(h.show(c), plain(m, c)) && h.count.bad == 0);
    // the stream cut short by 10 units (its last, in the last row)
    CHECK(same(h.show(a), A));
    const size_t cut = 10 * size_t(m.unit.cells());
    c = b;
    std::copy(a.end() - ptrdiff_t(cut), a.end(), c.end() - ptrdiff_t(cut));
    for (int k = 1; k <= hdz::kHideFrames; k++) CHECK(same(h.show(b, b.size() - cut), plain(m, c)) && h.count.bad == 40);
    std::fill(c.end() - ptrdiff_t(cut), c.end(), uint8_t(0));
    CHECK(same(h.show(b, b.size() - cut), plain(m, c)));
    // the one that half fits
    hdztx::Picture flat = slope(m);
    for (auto &row : flat.y) std::fill(std::begin(row), std::end(row), 100.f);
    const Where at{4, 7, 0};
    for (const bool many : {false, true}) {
      flat.y[at.r][2 * at.u] = 114;
      hdztx::encode(flat, m, a);
      flat.y[at.r][2 * at.u] = 76;
      hdztx::encode(flat, m, b);
      const std::vector<uint8_t> before = plain(m, a), came = plain(m, b);
      Hiding half{m};
      CHECK(same(half.show(a), before));
      uint8_t *const block = block_of(b, m, at);
      const auto doubt = [&](int i) { block[Bit(i, m.unit.luma).cell] |= uint8_t(Bit(i, m.unit.luma).mask << hdz::kDoubtShift); };
      for (int i = many ? 0 : 29; i < (many ? 2 * m.unit.luma : 33); i++) doubt(i);
      CHECK(same(half.show(b), many ? before : came));
    }
    // the rows at random
    hdztx::Picture p = slope(m);
    hdztx::encode(p, m, a);
    for (int row = 20; row < 23; row++) {
      for (int x = 0; x < m.w / 8; x++) p.y[row][x] = float(rng() % 256);
      for (int u = 0; u < m.units; u++) p.cb[row][u] = float(rng() % 200) - 100, p.cr[row][u] = float(rng() % 200) - 100;
    }
    hdztx::encode(p, m, b);
    for (size_t i = 20 * m.row_cells(); i < 23 * m.row_cells(); i++)
      for (int k = 0; k < 4; k++) b[i] |= uint8_t((rng() % 5 == 0) << (hdz::kDoubtShift + k));
    Hiding rows{m};
    rows.show(a);
    const std::vector<uint8_t> &shown = rows.show(b);
    int off = 0;  // blocks of theirs with a level more than 1 off
    for (int y = 160; y < 184; y += 8)
      for (int x = 0; x < m.w; x += 8) {
        bool is = false;
        for (int i = 0; i < 8; i++)
          for (int k = 0; k < 32; k++) is |= std::abs(shown[(size_t(y + i) * m.w + x) * 4 + k] - A[(size_t(y + i) * m.w + x) * 4 + k]) > 1;
        off += is;
      }
    if (g_verbose) std::printf("three rows at random, %s: %d of %d blocks are not the picture before's\n", m.name, off, 3 * m.w / 8);
    CHECK(off < 3 * m.w / 8 / 10);
  }
}

// Rows may be decoded by several threads, kHideRows at a time (radio/hdz_watch.cpp RowPair): in whatever order, the
// picture is the one a single call gives. A frame of noise, every fourth cell in doubt, after one that is right.
static void rows_in_any_order() {
  std::mt19937 rng(5);
  for (const hdz::Mode *mp : hdz::kModes) {
    const hdz::Mode &m = *mp;
    std::vector<uint8_t> a, b;
    hdztx::encode(slope(m), m, a);
    b = a;
    for (uint8_t &c : b)
      if (rng() % 4 == 0) c = uint8_t((c ^ (rng() % 8 == 0 ? rng() & hdz::kCellBits : 0)) | hdz::kAllDoubts);
    Hiding whole{m}, parts{m};
    whole.show(a), parts.show(a);
    const std::vector<uint8_t> want = whole.show(b), drawn = plain(m, b);
    const hdz::Hide hide = parts.state.from(m, 0, m.rows);
    for (int from = (m.rows - 1) / hdz::kHideRows * hdz::kHideRows; from >= 0; from -= hdz::kHideRows)
      hdz::decode_rows(m, b.data(), b.size(), parts.out.data(), from, std::min(from + hdz::kHideRows, m.rows), nullptr, &hide);
    CHECK(parts.out == want && !same(want, drawn));
  }
}

// The Hide's memory (blocks.h HideState): kept from one picture to the next of the same mode, from the row a strip
// begins at; none for a first picture, one of another mode than the last (as again on going back to the first), or
// after clear(); none of a picture given in strips that never finished.
static void the_hides_memory() {
  hdz::HideState s;
  const hdz::Mode &m = hdz::k720p60, &other = hdz::k540p90crop;
  const size_t row = size_t(m.units) * 4, cells = size_t(m.units) * m.unit.cells();  // ages and cells a row
  hdz::Hide h = s.from(m, 0, m.rows);
  CHECK(std::all_of(h.age, h.age + m.rows * row, [](uint8_t a) { return a == hdz::kHideNothing; }));
  h.age[5] = 1, h.age[3 * row + 2] = 2;
  const hdz::Hide h3 = s.from(m, 3, m.rows);
  CHECK(h3.age[2] == 2 && h3.shown == h.shown + 3 * cells && s.from(m, 0, m.rows).age[5] == 1);
  CHECK(s.from(other, 0, other.rows).age[5] == hdz::kHideNothing);
  s.from(other, 0, other.rows).age[7] = 1;
  CHECK(s.from(m, 0, m.rows).age[7] == hdz::kHideNothing && s.from(m, 0, m.rows).age[5] == hdz::kHideNothing);
  s.from(m, 0, m.rows).age[7] = 1;
  s.clear();
  CHECK(s.from(m, 0, m.rows).age[7] == hdz::kHideNothing);
  // In strips: what the strips of a picture that never finished left is taken back when the next picture begins (as
  // a decoder of whole frames never had them); a finished picture's stays.
  const uint8_t was = s.from(m, 0, m.rows).shown[0];
  s.from(m, 0, m.rows).age[5] = 1;
  hdz::Hide a = s.from(m, 0, 10);
  a.age[5] = 2, a.shown[0] = uint8_t(was + 1);
  s.from(m, 10, 20).age[2] = 3;  // (row 10's)
  const hdz::Hide b = s.from(m, 0, 10);  // the next picture: the one before never finished
  CHECK(b.age[5] == 1 && b.shown[0] == was && b.age[10 * row + 2] == hdz::kHideNothing);
  b.age[5] = 4;
  s.from(m, 10, m.rows).age[2] = 5;  // its last rows
  const hdz::Hide c = s.from(m, 0, m.rows);
  CHECK(c.age[5] == 4 && c.age[10 * row + 2] == 5);
}

// Each cell's doubts (doubt.h), as the front end gives them: on a clean signal hardly any; on a weak one a bit is wrong far
// more often where it is doubted than where not, at a rate around the chance the block decoder counts it with (0.15:
// block_repair.h Doubted). Without set_doubt no cell is doubted, however weak the signal.
static void the_cells_doubt() {
  for (const double snr : {30.0, 13.0, 12.9}) {
    const bool doubt = snr != 12.9;
    hdztx::Options o;
    o.offset_hz = 1e6;
    o.snr_db = snr;
    o.status = hdztx::vtx_byte(*o.mode);
    hdztx::Transmitter tx(o);
    hdz::FrontEnd fe(o.offset_hz);
    fe.set_doubt(doubt);
    Sent sent{tx};
    double n[2][2] = {}, wrong[2][2] = {};  // [sign, level bits][not doubted, doubted]
    const auto on_frame = [&](const uint8_t *cells, size_t cnt, const hdz::Mode &mode, int, int) {
      const Sent::Match best = sent.nearest(cells, cnt, mode);
      if (best.equal < 0.5) return;
      const auto &s = sent.frames[size_t(best.frame)];
      for (size_t i = 0; i < cnt && i < s.size(); i++)
        for (int b = 0; b < 4; b++) {
          const int d = cells[i] >> (hdz::kDoubtShift + b) & 1;
          n[b / 2][d]++, wrong[b / 2][d] += (cells[i] ^ s[i]) >> b & 1;
        }
    };
    std::vector<int16_t> a(2 * 16384);
    for (size_t done = 0; done < size_t(0.3 * hdztx::kFs); done += 16384) {
      tx.next(a.data(), nullptr, 16384);
      fe.push(a.data(), 16384, on_frame);
    }
    for (int k = 0; k < 2; k++) {
      const double all = n[k][0] + n[k][1], share = n[k][1] / all, in = wrong[k][1] / std::max(n[k][1], 1.0), out = wrong[k][0] / n[k][0];
      if (g_verbose)
        std::printf("%.1f dB%s: %s bits doubted %5.2f %%, wrong there %.4f, elsewhere %.5f\n", snr, doubt ? "" : " (not asked)",
                    k ? "level" : "sign ", 100 * share, in, out);
      CHECK(all > 2e6);
      if (!doubt) CHECK(n[k][1] == 0);
      else if (snr > 20) CHECK(share < (k ? 0.02 : 0.0001));
      else CHECK(share > 0.01 && in > 0.07 && in < 0.25 && in > (k ? 10 : 50) * out);
    }
  }
}

// A cell's doubts know a carrier that runs worse than its symbols (doubt.h CarrierNoise). A steady tone half way between
// two carriers, a twenty-fifth of the signal's amplitude: each of the two takes 0.4 of its power, as much as it has of its
// own, and the ones around them less. Their cells' sign bits come out wrong often, well clear of the lines a symbol as
// clean as this one draws around its doubts (by the symbol's noise alone three in four of the wrong ones are not
// doubted): nearly all of them are, and few cells else.
static void the_doubt_knows_a_bad_carrier() {
  hdztx::Options o;
  o.offset_hz = 1e6;
  o.snr_db = 30;
  o.status = hdztx::vtx_byte(*o.mode);
  hdztx::Transmitter tx(o);
  hdz::FrontEnd fe(o.offset_hz);
  fe.set_doubt(true);
  Sent sent{tx};
  double wrong = 0, wrong_doubted = 0, doubted = 0, all = 0;
  int frames = 0;
  const auto on_frame = [&](const uint8_t *cells, size_t cnt, const hdz::Mode &mode, int, int) {
    const Sent::Match best = sent.nearest(cells, cnt, mode);
    if (best.equal < 0.5 || frames++ < 6) return;  // (the first frames: the carriers' means settling)
    const auto &s = sent.frames[size_t(best.frame)];
    for (size_t i = 0; i < cnt && i < s.size(); i++) {
      const int w = (cells[i] ^ s[i]) & 3, d = cells[i] >> hdz::kDoubtShift & 3;  // (its two sign bits)
      wrong += w != 0, wrong_doubted += w && (w & ~d) == 0, doubted += d != 0, all++;
    }
  };
  std::vector<int16_t> a(2 * 16384);
  const double f_tone = (o.offset_hz + 100.5 * 27e6 / 1024) / hdztx::kFs;  // cycles a sample
  double amp = 0;
  for (size_t done = 0; done < size_t(0.4 * hdztx::kFs); done += 16384) {
    tx.next(a.data(), nullptr, 16384);
    if (amp == 0) {
      double p = 0;
      for (int16_t v : a) p += double(v) * v;
      amp = 0.04 * std::sqrt(p / 16384);  // of the signal's rms (I and Q together)
    }
    for (size_t i = 0; i < 16384; i++) {
      const double ph = 2 * M_PI * std::fmod(f_tone * double(done + i), 1.0);
      a[2 * i] = int16_t(std::lround(a[2 * i] + amp * std::cos(ph))), a[2 * i + 1] = int16_t(std::lround(a[2 * i + 1] + amp * std::sin(ph)));
    }
    fe.push(a.data(), 16384, on_frame);
  }
  if (g_verbose)
    std::printf("a tone on two carriers: %.0f cells with a wrong sign bit of %.0f, %.1f %% of them doubted; %.2f %% of all cells doubted\n",
                wrong, all, 100 * wrong_doubted / std::max(wrong, 1.0), 100 * doubted / std::max(all, 1.0));
  CHECK(all > 1e6 && wrong > 1000);
  CHECK(wrong_doubted > 0.85 * wrong);
  CHECK(doubted < 0.02 * all);
}

// A cell's doubts know the channel at its carrier (channel.h gains_from, `share`): an echo of 0.8 puts some carriers in
// notches of 14 dB, and their noise is raised with them. Nearly all the wrong sign bits are there, and 0.98 of them are
// doubted.
static void the_doubt_knows_a_notch() {
  hdztx::Options o;
  o.offset_hz = 1e6;
  o.snr_db = 16;
  o.echo = 0.8;
  o.status = hdztx::vtx_byte(*o.mode);
  hdztx::Transmitter tx(o);
  hdz::FrontEnd fe(o.offset_hz);
  fe.set_doubt(true);
  Sent sent{tx};
  double wrong = 0, wrong_doubted = 0, doubted = 0, all = 0;
  const auto on_frame = [&](const uint8_t *cells, size_t cnt, const hdz::Mode &mode, int, int) {
    const Sent::Match best = sent.nearest(cells, cnt, mode);
    if (best.equal < 0.5) return;
    const auto &s = sent.frames[size_t(best.frame)];
    for (size_t i = 0; i < cnt && i < s.size(); i++) {
      const bool w = ((cells[i] ^ s[i]) & 3) != 0, d = (cells[i] >> hdz::kDoubtShift & 3) != 0;
      wrong += w, wrong_doubted += w && d, doubted += d, all++;
    }
  };
  std::vector<int16_t> a(2 * 16384);
  for (size_t done = 0; done < size_t(0.25 * hdztx::kFs); done += 16384) {
    tx.next(a.data(), nullptr, 16384);
    fe.push(a.data(), 16384, on_frame);
  }
  if (g_verbose)
    std::printf("an echo of 0.8: %.2f %% of the cells with a wrong sign bit, %.1f %% of them doubted; %.2f %% of all doubted\n",
                100 * wrong / all, 100 * wrong_doubted / wrong, 100 * doubted / all);
  CHECK(all > 5e5 && wrong > 5000);
  CHECK(wrong_doubted > 0.9 * wrong && doubted < 0.12 * all);
}

// Each carrier's noise (doubt.h CarrierNoise) is measured on its picture cells alone. Of two carriers, one has a cell
// in every other symbol only, and in the others (a pilot's or no cell) lies far from every point (40 times the
// symbol's noise); the other's cells run 2.25 times worse than their symbols. After 4000 symbols (kCarrierEvery is
// odd: the symbols measured alternate too), a cell of each 0.04 from its sign's line, clear of doubt by the symbol's
// noise (t = 7.2): the second carrier's is doubted, the first's not, and nothing else is.
static void the_carrier_noise_is_its_cells() {
  constexpr int NB = hdz::EqIn::NB;
  const int pilot = 100, bad = 600;
  const float inv_mean = 100, u = 0.447f * inv_mean;  // (s2: 0.01 a cell)
  std::vector<float> z(2 * NB, 0.447f);
  std::vector<uint8_t> cell(NB, 1), c(NB);
  const std::vector<float> share(NB, 1.0f);  // (a flat channel)
  hdz::CarrierNoise noise;
  for (int s = 0; s < 4000; s++) {
    cell[pilot] = s % 2;
    z[2 * pilot] = z[2 * pilot + 1] = cell[pilot] ? 0.447f : 0.0f;
    z[2 * bad] = 0.447f + 0.15f;
    noise.add_doubts(z.data(), cell.data(), inv_mean, u, share.data(), c.data());
  }
  std::fill(c.begin(), c.end(), uint8_t(0));
  cell[pilot] = 1;
  z[2 * pilot] = z[2 * bad] = 0.04f;
  noise.add_doubts(z.data(), cell.data(), inv_mean, u, share.data(), c.data());
  CHECK(c[NB - 1 - bad] == 1 << hdz::kDoubtShift && c[NB - 1 - pilot] == 0);
  CHECK(std::count(c.begin(), c.end(), uint8_t(0)) == NB - 1);
}

// The decoder with hiding on (Decoder::Options::hide) gives a clean signal's frames as without: nothing is hidden. (To a
// level: the blocks are drawn by other code then, whose sums clang rounds otherwise on arm64, for 1 pixel in 45.) On a
// weak one (12 dB) its pictures are far nearer the ones sent: of the 8 x 8 blocks that are off by more than 24 levels
// without, fewer than one in five are left.
static void a_clean_picture_and_a_weak_one() {
  for (const double snr : {30.0, 12.0}) {
    hdztx::Options o;
    o.offset_hz = 1e6;
    o.snr_db = snr;
    o.status = hdztx::vtx_byte(*o.mode);
    hdztx::Transmitter tx(o);
    hdz::Decoder shown({o.offset_hz}), hiding({o.offset_hz, 1, hdz::Band::Wide, true});
    std::vector<std::vector<uint8_t>> frames[2], sent;
    const auto keep = [](std::vector<std::vector<uint8_t>> &to) {
      return [&to](const uint8_t *rgbx, const hdz::Mode &m) { to.emplace_back(rgbx, rgbx + size_t(m.w) * m.h * 4); };
    };
    const hdz::Decoder::FrameFn on_shown = keep(frames[0]), on_hiding = keep(frames[1]);
    std::vector<int16_t> a(2 * 16384);
    for (size_t done = 0; done < size_t(0.3 * hdztx::kFs); done += 16384) {
      tx.next(a.data(), nullptr, 16384);
      shown.push(a.data(), 16384, on_shown);
      hiding.push(a.data(), 16384, on_hiding);
    }
    for (int f = 0; f < tx.frames_begun(); f++) sent.push_back(plain(*o.mode, tx.cells_of(f)));
    // the blocks off in a picture, against the sent one it is nearest
    const auto off = [&](const std::vector<uint8_t> &px) {
      int least = o.mode->rows * o.mode->w / 8;
      for (const auto &s : sent) {
        int n = 0;
        for (int y = 0; y < o.mode->h; y += 8)
          for (int x = 0; x < o.mode->w; x += 8) {
            int d = 0;
            for (int i = 0; i < 64; i++) {
              const size_t at = (size_t(y + i / 8) * o.mode->w + x + i % 8) * 4;
              for (int k = 0; k < 3; k++) d += std::abs(px[at + k] - s[at + k]);
            }
            n += d > 24 * 192;
          }
        least = std::min(least, n);
      }
      return least;
    };
    int other = 0, wrong[2] = {};
    for (size_t f = 0; f < frames[0].size() && f < frames[1].size(); f++) {
      const std::vector<uint8_t> &a = frames[0][f], &b = frames[1][f];
      other += a.size() != b.size() || !std::equal(a.begin(), a.end(), b.begin(), [](int p, int q) { return std::abs(p - q) <= 1; });
      if (snr < 20) wrong[0] += off(frames[0][f]), wrong[1] += off(frames[1][f]);
    }
    if (g_verbose)
      std::printf("the decoder at %.0f dB: %zu frames, %d of them other with hiding; blocks off %d without, %d with\n", snr, frames[0].size(), other,
                  wrong[0], wrong[1]);
    CHECK(frames[0].size() >= 15 && frames[1].size() == frames[0].size());
    if (snr > 20) CHECK(other == 0);
    else CHECK(wrong[0] > 100 && 5 * wrong[1] < wrong[0]);
  }
}

// With hiding on, a front end in strips (FrontEnd::set_strips) gives the whole-frame front end's pictures, picture for
// picture: two front ends on the same samples, each one's rows decoded as hdz::Decoder decodes them (hdz.cpp), on a
// weak signal (14 dB) through fades, 40 dB down for 0.6 of a frame every 37 ms (with edges of 0.1 ms), and then with
// every 40th bank of samples lost as well (FrontEnd::push_lost). There frames are given up after some of their strips
// (what those left in the Hide's memory is taken back: HideState), strips are of symbols that are noise alone (none is
// passed over: FrontEnd::frame_symbol) and the frame's count of symbols passed over moves a symbol (it doubts no cell a
// strip may have given: SkipCount::settle). Each of those once made a picture differ, and the Hide's memory carried
// it on into the pictures after.
static void strips_give_the_whole_frames_pictures() {
  constexpr size_t kBank = 8192;
  const auto fade = [](double t, double len) {
    const double p = std::fmod(t, 0.037), e = 1e-4;
    const double db = p < e ? -40 * p / e : p < len + e ? -40 : p < len + 2 * e ? -40 * (len + 2 * e - p) / e : 0;
    return std::pow(10, db / 20);
  };
  struct Side {  // a front end, and the pictures its rows make
    hdz::FrontEnd fe;
    hdz::HideState hidden;
    std::vector<uint8_t> rgbx = std::vector<uint8_t>(size_t(hdz::MAX_W) * hdz::MAX_H * 4);
    std::vector<uint64_t> pictures;  // each finished one's hash (FNV-1a)
    int parts = 0, under_way = 0, cut = 0;  // calls; rows of the picture under way; pictures that never finished
    const hdz::FrontEnd::FrameFn on_rows = [this](const uint8_t *cells, size_t n, const hdz::Mode &m, int row0, int row1) {
      parts++, cut += row0 != under_way;
      const hdz::Hide hide = hidden.from(m, row0, row1);
      hdz::decode_rows(m, cells, n, rgbx.data() + size_t(8 * row0) * m.w * 4, 0, row1 - row0, nullptr, &hide);
      under_way = row1 == m.rows ? 0 : row1;
      if (under_way) return;
      uint64_t h = 1469598103934665603ull;
      for (size_t i = 0; i < size_t(m.w) * m.h * 4; i++) h = (h ^ rgbx[i]) * 1099511628211ull;
      pictures.push_back(h);
    };
    Side(const hdz::Mode &m, int strip_rows) : fe(1e6, 1, m.band) { fe.set_doubt(true), fe.set_strips(strip_rows); }
  };
  int cut = 0;  // frames given up after a strip, over all the runs: the take-back is theirs to show
  for (const hdz::Mode *m : {&hdz::k720p60, &hdz::k540p90crop})
    for (const size_t lose_every : {size_t(0), size_t(40)}) {
      hdztx::Options o;
      o.mode = m;
      o.offset_hz = 1e6;
      o.snr_db = 14;
      o.fade_a = [fade, len = 0.6 / m->fps()](double t) { return fade(t, len); };
      hdztx::Transmitter tx(o);
      Side whole(*m, 0), strips(*m, 10);
      std::vector<int16_t> a(2 * kBank);
      for (size_t bank = 0; bank < size_t(0.6 * hdztx::kFs) / kBank; bank++) {
        tx.next(a.data(), nullptr, kBank);
        for (Side *s : {&whole, &strips})
          if (lose_every && bank % lose_every == lose_every - 1) s->fe.push_lost(kBank, s->on_rows);
          else s->fe.push(a.data(), kBank, s->on_rows);
      }
      int differ = 0;
      for (size_t i = 0; i < whole.pictures.size(); i++) differ += i >= strips.pictures.size() || strips.pictures[i] != whole.pictures[i];
      if (g_verbose)
        std::printf("strips, %s through fades%s: %zu pictures whole, %zu from %d strips, %d given up after some of "
                    "theirs; %d differ\n", m->name, lose_every ? " and lost banks" : "", whole.pictures.size(),
                    strips.pictures.size(), strips.parts, strips.cut, differ);
      CHECK(whole.pictures.size() >= size_t(0.3 * m->fps()) && whole.parts == int(whole.pictures.size()));
      CHECK(strips.parts >= 2 * int(strips.pictures.size()));
      cut += strips.cut;
      CHECK(strips.pictures == whole.pictures);
    }
  CHECK(cut > 0);
}

// A symbol a fade has spoiled is doubted whole (doubt.h SpoiledSymbols) in one frame fewer than the Hide keeps a block
// for, and again only after it has been received well; each symbol of the frame by itself, and none before it was ever
// received well.
constexpr int kSpoiledFrames = hdz::kHideFrames - 1;
static void a_spoiled_symbols_frames() {
  const float well = 0.02f, middling = 0.06f, bad = 0.1f;  // (mean squared errors a cell)
  hdz::SpoiledSymbols symbols;
  CHECK(!symbols.whole(5, bad));  // (a lock's first frames)
  for (int again = 0; again < 2; again++) {
    CHECK(!symbols.whole(5, well));
    for (int f = 0; f < kSpoiledFrames; f++) CHECK(symbols.whole(5, bad) && !symbols.whole(5, middling));
    for (int f = 0; f < 3; f++) CHECK(!symbols.whole(5, bad) && !symbols.whole(5, middling));
    CHECK(!symbols.whole(6, bad));
  }
  symbols.whole(5, well), symbols.reset();
  CHECK(!symbols.whole(5, bad));
}

// Through the front end and the block decoder: a strong signal that falls by 19 dB, for a frame and a half or for good.
// The symbols that are bad then are doubted whole in the first frames and in none after. The picture (the test card's
// bars, which stand still) has hardly a wrong block in those, so none through the short fade, where the cells' own
// doubts alone leave up to 9 % of them wrong; and on the signal that stays weak about what those leave (10 to 14 %),
// where symbols doubted whole every time leave half.
static void a_short_fade_and_a_signal_that_stays_weak() {
  for (const hdz::Mode *m : {&hdz::k720p60, &hdz::k540p90crop})
    for (const bool stays : {false, true}) {
      const double from = 0.12, to = stays ? 1 : from + 1.5 / m->fps();
      hdztx::Options o;
      o.mode = m;
      o.offset_hz = 1e6;
      o.snr_db = 25;
      o.status = hdztx::vtx_byte(*m);
      o.fade_a = [from, to](double t) { return t > from && t < to ? 0.112 : 1.0; };
      hdztx::Transmitter tx(o);
      hdz::FrontEnd fe(o.offset_hz, 1, m->band);
      fe.set_doubt(true);
      hdz::HideState hidden;
      const std::vector<uint8_t> sent = plain(*m, tx.cells_of(0));
      std::vector<uint8_t> rgbx(sent.size());
      std::vector<double> whole;  // of each frame since the fall: its cells with every doubt
      std::vector<int> wrong;     // ... and the 8 x 8 blocks of its bars that are off by more than 24 levels
      double t = 0;
      const auto on_frame = [&](const uint8_t *cells, size_t n, const hdz::Mode &mode, int, int) {
        if (&mode != m) return;
        const hdz::Hide hide = hidden.from(mode, 0, mode.rows);
        hdz::decode_frame(mode, cells, n, rgbx.data(), nullptr, &hide);
        if (t < from) return;
        const auto all = std::count_if(cells, cells + n, [](uint8_t c) { return c >= hdz::kAllDoubts; });
        whole.push_back(double(all) / double(n));
        wrong.push_back(0);
        for (int y = 0; y < m->rows * 2 / 3 * 8; y += 8)
          for (int x = 0; x < m->w; x += 8) {
            int d = 0;
            for (int i = 0; i < 64; i++)
              for (int k = 0; k < 3; k++) {
                const size_t at = (size_t(y + i / 8) * m->w + x + i % 8) * 4 + k;
                d += std::abs(rgbx[at] - sent[at]);
              }
            wrong.back() += d > 24 * 192;
          }
      };
      std::vector<int16_t> a(2 * 8192);
      for (; t < from + 14 / m->fps(); t += 8192 / hdztx::kFs) {
        tx.next(a.data(), nullptr, 8192);
        fe.push(a.data(), 8192, on_frame);
      }
      if (g_verbose) {
        std::printf("%s, %s: cells doubted whole, %%, and wrong blocks by frame:", m->name,
                    stays ? "weak for good" : "a short fade");
        for (size_t f = 0; f < whole.size(); f++) std::printf(" %.0f/%d", 100 * whole[f], wrong[f]);
        std::printf("\n");
      }
      const double bars = double(m->rows * 2 / 3) * m->w / 8;
      CHECK(whole.size() >= 12);
      for (size_t f = 0; f < whole.size(); f++) {
        const bool settled = f >= 2 * size_t(kSpoiledFrames);  // (the Hide's four frames over as well)
        if (stays && f > 0 && f < size_t(kSpoiledFrames)) CHECK(whole[f] > 0.5);  // (the fall is somewhere in frame 0)
        if (settled) CHECK(whole[f] < (stays ? 0.2 : 0.001));  // (weak, a cell in twelve has every doubt of its own)
        CHECK(wrong[f] < (!stays || f < size_t(kSpoiledFrames) ? 0.005 : settled ? 0.2 : 0.3) * bars);
      }
    }
}

int main(int argc, char **argv) {
  g_verbose = argc > 1 && std::strcmp(argv[1], "-v") == 0;
  one_wrong_bit();
  const Arithmetic machines = hdz::default_arithmetic();
  for (const Arithmetic a : {Arithmetic::Float, Arithmetic::Half}) {  // (Half only where the machine has it)
    hdz::set_default_arithmetic(a);
    the_block_before();
    rows_in_any_order();
  }
  hdz::set_default_arithmetic(machines);
  the_hides_memory();
  the_cells_doubt();
  the_doubt_knows_a_bad_carrier();
  the_doubt_knows_a_notch();
  the_carrier_noise_is_its_cells();
  a_spoiled_symbols_frames();
  a_short_fade_and_a_signal_that_stays_weak();
  a_clean_picture_and_a_weak_one();
  strips_give_the_whole_frames_pictures();
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
