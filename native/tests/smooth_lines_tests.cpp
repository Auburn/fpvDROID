// kp_smooth_lines_tests: Smooth lines (Deinterlacer, deinterlace.h; ctest: "smooth_lines.*"), on fields made here: the
// lines made up from one field, and those held against the picture before.
//
//   kp_smooth_lines_tests              every case; exits 1 if any fails
//   kp_smooth_lines_tests NAME...      those cases alone (--list: their names), as ctest runs them: an entry a case
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <utility>
#include <vector>

#include "cases.h"
#include "decoder_tests.h"
#include "deinterlace.h"

using Px = std::vector<uint8_t>;

// A pixel made up between two field rows from the field alone stays between the pixels straight above and below it,
// colour by colour, whichever of its five directions the search took. In fine texture and in noise it takes chance
// ones, which would bring values in from across an edge. A clean diagonal edge is still drawn along the diagonal.
static void they_stay_between_their_neighbours() {
  const int W = 64, A = 16;
  const size_t rowb = static_cast<size_t>(W) * 4;
  Deinterlacer deint;
  Px field(rowb * A), frame(rowb * 2 * A);
  const Px all(A, 1);  // (every row drawn)
  const auto line = [&](int y) { return frame.data() + y * rowb; };
  // The frame smooth lines makes of the field; true when the field's own rows are in it as they are
  const auto smooth = [&](bool upper) {
    deint.forget();
    deint.smooth(field.data(), all.data(), upper, W, A, frame.data(), 0, 2 * A);
    bool kept = true;
    for (int y = upper ? 0 : 1; y < 2 * A; y += 2)
      kept &= std::equal(line(y), line(y) + rowb, field.data() + (y >> 1) * rowb);
    return kept;
  };
  // The bytes of the lines made up that are outside the frame lines above and below them (the field's rows; at the
  // frame's edge, the one there is)
  const auto outside = [&](bool upper) {
    int n = 0;
    for (int y = upper ? 1 : 0; y < 2 * A; y += 2) {
      const uint8_t *above = line(y > 0 ? y - 1 : y + 1), *below = line(y < 2 * A - 1 ? y + 1 : y - 1);
      for (size_t i = 0; i < rowb; i++)
        n += line(y)[i] < std::min(above[i], below[i]) || line(y)[i] > std::max(above[i], below[i]);
    }
    return n;
  };
  Noise nz{0x9e3779b97f4a7c15ull};
  for (auto &v : field) v = static_cast<uint8_t>(nz.uniform() * 256);  // texture as fine as it gets ...
  for (size_t i = 3; i < field.size(); i += 4) field[i] = 255;         // (... in RGBX)
  for (const bool upper : {true, false}) {
    CHECK(smooth(upper));
    CHECK(outside(upper) == 0);  // (the search takes chance directions here: without the clamp, ~1400 bytes are)
  }
  // A clean diagonal edge, dark to bright, 2 pixels further left at each field row. Each line made up between two
  // rows has it halfway between theirs, at full contrast: a diagonal, where doubled lines would make a staircase.
  for (int r = 0; r < A; r++)
    for (int x = 0; x < W; x++)
      for (int c = 0; c < 3; c++) field[r * rowb + x * 4 + c] = x + 2 * r < 48 ? 30 : 220;
  const auto edge = [&](int y) {  // a frame line's first bright pixel
    int x = 0;
    while (x < W && line(y)[x * 4] == 30) x++;
    return x;
  };
  for (const bool upper : {true, false}) {
    CHECK(smooth(upper));
    bool diagonal = true;
    for (int y = upper ? 1 : 2; y < 2 * A - 1; y += 2) {  // the lines made up with a row above and below
      const int e = (edge(y - 1) + edge(y + 1)) / 2;
      for (int x = 0; x < W; x++)
        for (int c = 0; c < 3; c++) diagonal &= line(y)[x * 4 + c] == (x < e ? 30 : 220);
    }
    CHECK(diagonal);
  }
}

// What deinterlace.h says of a field's frame, worked out one pixel at a time. For each pixel of a line made up but the
// two at either end, the direction of the five whose two brightnesses are nearest, straight down at an advantage, the
// first of them in a tie; per byte the mean of the two pixels that way, kept between the pixels straight above and
// below. And then its colours moved together, by what brings its brightness to no further from the other field's row there
// than the brightness moved, by the most of it and the pixels beside it, in the rows above and below since the last field
// of this kind and in that row since the one before it; or than twice what that row stands out by from the two while its
// own neighbours do so too.
class PixelByPixel {
public:
  PixelByPixel(int W, int A) : _w(W), _a(A) {
    for (Kind &k : _kind) k = {std::vector<int>(size(), 0), std::vector<int>(size(), 255), std::vector<char>(A, 0)};
  }
  // The field f into the frame
  void field(const Px &f, const Px &drawn, bool upper, Px &frame) {
    const auto line = [&](Px &p, int y) { return p.data() + static_cast<size_t>(y) * _w * 4; };
    const int own = upper ? 0 : 1;
    for (int r = 0; r < _a; r++)
      if (drawn[r]) std::copy_n(f.data() + static_cast<size_t>(r) * _w * 4, _w * 4, line(frame, 2 * r + own));
    Kind &mine = _kind[upper];
    const Kind &other = _kind[!upper];
    for (int r = 0; r < _a; r++) {
      std::vector<int> d(_w);
      for (int x = 0; x < _w; x++) {
        const uint8_t *p = line(frame, 2 * r + own) + x * 4;
        int &b = mine.bright[at(r, x)];
        const int now = ((p[0] + p[2]) / 2 + p[1] + 1) / 2;
        d[x] = std::abs(now - std::exchange(b, now));
      }
      for (int x = 0; x < _w; x++)
        mine.moved[at(r, x)] =
            drawn[r] && mine.drawn[r] ? std::max({d[x], d[std::max(x - 1, 0)], d[std::min(x + 1, _w - 1)]}) : 255;
      mine.drawn[r] = drawn[r];
    }
    for (int y = 1 - own; y < 2 * _a; y += 2) {
      const int r = y / 2, rp = upper ? r : std::max(r - 1, 0), rq = upper ? std::min(r + 1, _a - 1) : r;
      if (!drawn[rp] && !drawn[rq]) continue;
      const uint8_t *p = line(frame, 2 * rp + own), *q = line(frame, 2 * rq + own);
      for (int x = 0; x < _w; x++) {
        int best = 0, cost = 255;
        for (int d = -2; d <= 2 && x >= 2 && x < _w - 2; d++) {
          const int apart = std::abs(mine.bright[at(rp, x + d)] - mine.bright[at(rq, x - d)]);
          const int c = std::min(255, apart + (d ? 6 + 2 * std::abs(d) : 0));
          if (c < cost) cost = c, best = d;
        }
        if (x < 2 || x >= _w - 2) {
          for (int i = x * 4; i < x * 4 + 4; i++) line(frame, y)[i] = static_cast<uint8_t>((p[i] + q[i] + 1) / 2);
          continue;
        }
        const int a = mine.bright[at(rp, x)], b = mine.bright[at(rq, x)], c = other.bright[at(r, x)];
        const int u = other.bright[at(std::max(r - 1, 0), x)], l = other.bright[at(std::min(r + 1, _a - 1), x)];
        const int over = std::min({c - a, c - b, std::max(u - a, l - b)});
        const int under = std::min({a - c, b - c, std::max(a - u, b - l)});
        const int moved = std::max({mine.moved[at(rp, x)], mine.moved[at(rq, x)], other.moved[at(r, x)]});
        const int far = std::max({moved, 2 * over, 2 * under});
        const int mean = (mine.bright[at(rp, x + best)] + mine.bright[at(rq, x - best)] + 1) / 2;
        const int bright = std::clamp(mean, std::min(a, b), std::max(a, b));
        const int by = std::clamp(bright, c - far, c + far) - bright;
        for (int i = x * 4; i < x * 4 + 4; i++) {
          const int m = (p[i + best * 4] + q[i - best * 4] + 1) / 2;
          const int s = std::clamp(m, int{std::min(p[i], q[i])}, int{std::max(p[i], q[i])});
          line(frame, y)[i] = static_cast<uint8_t>(i % 4 == 3 ? 255 : std::clamp(s + by, 0, 255));
        }
      }
    }
  }

private:
  struct Kind {
    std::vector<int> bright, moved;
    std::vector<char> drawn;
  };
  size_t size() const { return static_cast<size_t>(_w) * _a; }
  size_t at(int r, int x) const { return static_cast<size_t>(r) * _w + x; }
  int _w, _a;
  Kind _kind[2];
};

// Smooth lines against that, byte for byte, over a run of fields: parts of them still, parts moving, parts noise (every
// direction taken, and none where black is under white all about), with soft slopes (straight down throughout) and hard
// edges, some of their rows not drawn, and two fields of one kind in a row; for rows that end with a pass of 16 pixels
// and between two, in one go and in parts.
static void they_are_as_worked_out_pixel_by_pixel() {
  Noise nz{0x2545f4914f6cdd1dull};
  int frames = 0, off = 0, parts_off = 0;
  for (const int W : {20, 21, 24, 35, 36, 64, 720})
    for (const int A : {1, 2, 7}) {
      Deinterlacer in_one, in_parts;
      PixelByPixel worked_out(W, A);
      const Px still = [&] {
        Px p(static_cast<size_t>(W) * 8 * A);
        for (auto &v : p) v = static_cast<uint8_t>(nz.uniform() * 256);
        return p;
      }();
      Px want(still.size(), 0), whole = want, parts = want;
      for (int n = 0; n < 12; n++) {
        const bool upper = n < 7 ? n % 2 : n % 2 == 0;
        Px field(static_cast<size_t>(W) * 4 * A), drawn(A);
        for (int r = 0; r < A; r++) {
          drawn[r] = nz.uniform() > (n < 4 ? 0 : 0.15);
          for (int x = 0; x < W; x++)
            for (int c = 0; c < 4; c++) {
              const int y = 2 * r + !upper;
              const double slope = 40 + 150.0 * x / W + 3 * y + 10 * c;
              const bool edge = (x + y + n) % 40 < 3;  // (it moves)
              double v = slope;
              if (x * 4 < W) v = still[(static_cast<size_t>(y) * W + x) * 4 + c];
              else if (x * 2 < W) v = n % 4 < 2 ? nz.uniform() * 256 : r % 2 ? 0 : 255;
              else if (edge) v = 250 - 60 * c;
              else if (x % 8 < 4) v = slope + nz.uniform() * 12;
              field[(static_cast<size_t>(r) * W + x) * 4 + c] = static_cast<uint8_t>(std::min(v, 255.0));
            }
        }
        worked_out.field(field, drawn, upper, want);
        in_one.smooth(field.data(), drawn.data(), upper, W, A, whole.data(), 0, 2 * A);
        for (int y = 0; y < 2 * A; y += 3)
          in_parts.smooth(field.data(), drawn.data(), upper, W, A, parts.data(), y, y + 3);
        frames++;
        off += whole != want;
        parts_off += parts != want;
      }
    }
  const bool ok = frames == 7 * 3 * 12 && off == 0 && parts_off == 0;
  CHECK(ok);
  if (shown(ok))
    std::fprintf(stderr, "  smooth lines: %d frames, %d differ from the one worked out, %d in parts\n", frames, off, parts_off);
}

// A picture sent a field at a time: still(x, y) and, over it, a bright block `wide` pixels wide that goes `step` to the
// right each field. Its frames, as the decoder puts them out (kNtsc's rows).
static std::vector<Px> sent(int fields, int wide, int step) {
  constexpr int W = 64;
  std::vector<Px> pics;
  FieldFrames out(W, true, [&](const Frame &f) {
    pics.emplace_back(f.data, f.data + static_cast<size_t>(W) * f.height * 4);
  }, {});
  out.set_std(kNtsc);
  const PictureOpts p{.smooth_lines = true};
  for (int n = 0; n < fields; n++) {
    out.begin(n % 2, p);
    for (int r = 0; r < kNtsc.window.lines; r++) {
      const int y = 2 * r + 1 - n % 2;
      uint32_t *row = out.row(r, false);
      for (int x = 0; x < W; x++) {
        const bool letter = x >= 8 && x < 24 && (y / 3) % 3 == 0;
        const bool block = y >= 100 && y < 121 && x >= 24 + n * step && x < 24 + n * step + wide;
        row[x] = letter ? 0xffe0e0e0u : block ? 0xfff0f0f0u : 0xff404040u;
      }
      out.drawn(r, 0, p);
    }
  }
  out.begin(0, p);
  return pics;
}

// Level edges that stand still, every second one between two rows of the one field or of the other (strokes 3 lines
// high), are drawn as sent from the fourth picture on, the same in every picture. By one field alone the lines along
// them are half as bright in every second picture.
static void what_stands_still_is_drawn_as_sent() {
  constexpr int W = 64;
  const std::vector<Px> pics = sent(12, 0, 0);
  CHECK(pics.size() == 12);
  int wrong = 0;
  for (size_t i = 4; i < pics.size(); i++)
    for (int y = 2 * kNtsc.window.lit_from; y < 2 * kNtsc.window.lit_to; y++)
      for (int x = 0; x < W; x++)
        wrong += pics[i][(static_cast<size_t>(y) * W + x) * 4] != (x >= 8 && x < 24 && (y / 3) % 3 == 0 ? 0xe0 : 0x40);
  CHECK(wrong == 0);
  if (shown(wrong == 0)) std::fprintf(stderr, "  still strokes: %d pixels not as sent\n", wrong);
}

// A block that goes by leaves nothing behind and has no comb's teeth: in no picture is a pixel brighter or darker by
// more than a little than both of those above and below it, however wide the block is and however far it goes in a
// field (narrower than that, a place has it for one field alone).
static void what_moves_has_no_teeth() {
  constexpr int W = 64;
  for (const auto &[wide, step] : {std::pair{16, 1}, {16, 3}, {3, 4}, {6, 2}}) {
    const std::vector<Px> pics = sent(12, wide, step);
    int teeth = 0;
    for (size_t i = 4; i < pics.size(); i++)
      for (int y = 90; y < 130; y++)
        for (int x = 24; x < W; x++) {
          const auto g = [&](int l) { return int{pics[i][(static_cast<size_t>(l) * W + x) * 4 + 1]}; };
          teeth += g(y) > std::max(g(y - 1), g(y + 1)) + 20 || g(y) < std::min(g(y - 1), g(y + 1)) - 20;
        }
    CHECK(teeth == 0);
    if (shown(teeth == 0))
      std::fprintf(stderr, "  a block %d pixels wide, %d a field: %d pixels stand out\n", wide, step, teeth);
  }
}

static const TestCase kCases[] = {
    KP_CASE(they_stay_between_their_neighbours),
    KP_CASE(they_are_as_worked_out_pixel_by_pixel),
    KP_CASE(what_stands_still_is_drawn_as_sent),
    KP_CASE(what_moves_has_no_teeth),
};

int main(int argc, char **argv) {
  run_cases(kCases, argc, argv);
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
