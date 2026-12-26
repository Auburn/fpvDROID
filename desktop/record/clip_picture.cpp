#include "clip_picture.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace kp::desk {
namespace {

double lanczos3(double x) {
  if (x == 0) return 1;
  if (std::abs(x) >= 3) return 0;
  const double px = 3.14159265358979323846 * x;
  return 3 * std::sin(px) * std::sin(px / 3) / (px * px);
}

// v / 255 to the nearest, for v up to 255 * 255
inline int by_255(int v) { return (v + 128 + ((v + 128) >> 8)) >> 8; }

// R, G and B to luma and colour, limited range: luma has 219 levels from black to white, colour 224 from end to end. In
// 65536ths of a level: a sample times one of these, of which the upper half is kept, is one instruction for eight
// samples. (Each row's sums are such that greys have no colour.)
struct Matrix {
  uint16_t yr, yg, yb;  // (in 32768ths)
  uint16_t ur, ug, ub;  // (r's and g's are taken off)
  uint16_t vr, vg, vb;  // (g's and b's)
};
constexpr uint32_t share(double part, double levels) {
  return static_cast<uint32_t>(part * levels / 255 * 65536 + 0.5);
}
constexpr Matrix matrix(double r, double b) {  // the shares of red and blue in white
  Matrix m{};
  m.yr = share(r, 219) / 2, m.yg = share(1 - r - b, 219) / 2, m.yb = share(b, 219) / 2;
  m.ub = m.vr = share(0.5, 224);
  m.ur = share(r / (2 * (1 - b)), 224), m.ug = m.ub - m.ur;
  m.vb = share(b / (2 * (1 - r)), 224), m.vg = m.vr - m.vb;
  return m;
}
constexpr Matrix kBt601 = matrix(0.299, 0.114), kBt709 = matrix(0.2126, 0.0722);

inline uint16_t upper(uint16_t a, uint16_t b) { return static_cast<uint16_t>(uint32_t(a) * b >> 16); }

// R G B X apart
void colours_of(const uint8_t *__restrict rgbx, int n, int16_t *__restrict r, int16_t *__restrict g,
                int16_t *__restrict b) {
  for (int x = 0; x < n; x++) {
    uint32_t v;
    std::memcpy(&v, rgbx + size_t(x) * 4, 4);
    r[x] = static_cast<int16_t>(v & 255);
    g[x] = static_cast<int16_t>(v >> 8 & 255);
    b[x] = static_cast<int16_t>(v >> 16 & 255);
  }
}

void luma(const Matrix m, const int16_t *__restrict r, const int16_t *__restrict g, const int16_t *__restrict b, int n,
          uint8_t *__restrict y) {
  constexpr uint16_t kHalf = (16 << 7) + 64;  // (black, and rounding, in 128ths of a level)
  for (int x = 0; x < n; x++) {
    const uint16_t sum =
        upper(uint16_t(r[x] << 8), m.yr) + upper(uint16_t(g[x] << 8), m.yg) + upper(uint16_t(b[x] << 8), m.yb);
    y[x] = static_cast<uint8_t>(uint16_t(sum + kHalf) >> 7);
  }
}

// Two lines' colour into one of half the samples, each where the even columns are (H.264's and MPEG-2's place for it),
// from the columns either side by 1, 2, 1: the sums are 8 times a level. The lines have a sample before
// their first.
void sum_lines(const int16_t *__restrict a, const int16_t *__restrict b, int half, uint16_t *__restrict to) {
  for (int i = 0; i < half; i++) {
    const int x = 2 * i;
    to[i] = static_cast<uint16_t>(a[x - 1] + 2 * a[x] + a[x + 1] + b[x - 1] + 2 * b[x] + b[x + 1]);
  }
}
void colour(const Matrix m, const uint16_t *__restrict r, const uint16_t *__restrict g, const uint16_t *__restrict b,
            int half, uint8_t *__restrict uv) {
  constexpr uint16_t kHalf = (128 << 8) + 128;
  for (int i = 0; i < half; i++) {
    const uint16_t sr = r[i] << 5, sg = g[i] << 5, sb = b[i] << 5;
    uv[2 * i] = static_cast<uint8_t>(uint16_t(kHalf + upper(sb, m.ub) - upper(sr, m.ur) - upper(sg, m.ug)) >> 8);
    uv[2 * i + 1] = static_cast<uint8_t>(uint16_t(kHalf + upper(sr, m.vr) - upper(sg, m.vg) - upper(sb, m.vb)) >> 8);
  }
}

// Eight samples times eight weights, added up by twos: spelt so that Clang makes one instruction of it (pmaddwd, or its
// like on ARM).
typedef int16_t S8 __attribute__((vector_size(16)));
typedef int32_t I8 __attribute__((vector_size(32)));
typedef int32_t I4 __attribute__((vector_size(16)));
inline I4 times(const int16_t *samples, const int16_t *weights) {
  S8 s, w;
  std::memcpy(&s, samples, sizeof s);
  std::memcpy(&w, weights, sizeof w);
  const I8 p = __builtin_convertvector(s, I8) * __builtin_convertvector(w, I8);
  return __builtin_shufflevector(p, p, 0, 2, 4, 6) + __builtin_shufflevector(p, p, 1, 3, 5, 7);
}

}  // namespace

bool ClipPicture::takes(int in_w, int out_w) {
  return in_w > 0 && out_w > 0 && out_w * 4 >= in_w * 3 && out_w <= in_w * 4;
}

ClipPicture::ClipPicture(int in_w, int in_h, int out_w, int out_h, bool bt709)
    : _in_w(in_w), _in_h(in_h), _out_w(out_w), _out_h(out_h), _first_row((in_h - out_h) / 2), _bt709(bt709) {
  for (auto &c : _in.c) c.assign(size_t(in_w) + 2 * kPad, 0);
  for (auto &two : _two)
    for (auto &c : two.c) c.assign(size_t(out_w) + 2 * kPad, 0);
  for (auto &s : _sums) s.assign(out_w / 2, 0);
  if (in_w == out_w) return;
  const double scale = double(in_w) / out_w, stretch = std::max(scale, 1.0);
  _taps.resize(out_w);
  for (int o = 0; o < out_w; o++) {
    const double centre = (o + 0.5) * scale - 0.5;  // pixel centres line up at both edges
    Taps &t = _taps[o];
    t.first = static_cast<int>(std::floor(centre - 3 * stretch)) + 1;
    std::array<double, kTaps> w{};
    double sum = 0;
    for (int k = 0; k < kTaps; k++) sum += w[k] = lanczos3((t.first + k - centre) / stretch);
    int left = 1 << kShift, largest = 0;
    for (int k = 0; k < kTaps; k++) {
      t.weight[k] = static_cast<int16_t>(std::lround(w[k] / sum * (1 << kShift)));
      left -= t.weight[k];
      if (t.weight[k] > t.weight[largest]) largest = k;
    }
    // (what rounding left over, so that a level surface stays level to the last bit)
    t.weight[largest] = static_cast<int16_t>(t.weight[largest] + left);
  }
  while (_taps.size() % 4) _taps.push_back(_taps.back());
}

// One of the clip's lines, before the layer, with its edge samples repeated beside it.
void ClipPicture::line(const uint8_t *rgbx, int row, Rgb &out) {
  Rgb &in = _taps.empty() ? out : _in;
  colours_of(rgbx + size_t(row) * _in_w * 4, _in_w, in.c[0].data() + kPad, in.c[1].data() + kPad,
             in.c[2].data() + kPad);
  if (_taps.empty()) return;
  for (int c = 0; c < 3; c++) {
    int16_t *from = _in.c[c].data() + kPad;
    std::fill(from - kPad, from, from[0]);
    std::fill(from + _in_w, from + _in_w + kPad, from[_in_w - 1]);
    int16_t *__restrict to = out.c[c].data() + kPad;
    for (int o = 0; o < _out_w; o += 4) {  // (four at a time: the width is made up to such a number, into the padding)
      const Taps *t = &_taps[o];
      const I4 a = times(from + t[0].first, t[0].weight.data()), b = times(from + t[1].first, t[1].weight.data());
      const I4 c4 = times(from + t[2].first, t[2].weight.data()), d = times(from + t[3].first, t[3].weight.data());
      const I4 ab = __builtin_shufflevector(a, b, 0, 1, 4, 5) + __builtin_shufflevector(a, b, 2, 3, 6, 7);
      const I4 cd = __builtin_shufflevector(c4, d, 0, 1, 4, 5) + __builtin_shufflevector(c4, d, 2, 3, 6, 7);
      I4 sum = __builtin_shufflevector(ab, cd, 0, 2, 4, 6) + __builtin_shufflevector(ab, cd, 1, 3, 5, 7);
      sum = (sum + (1 << (kShift - 1))) >> kShift;
      sum &= sum > 0;
      const I4 over = sum > 255;
      sum = (sum & ~over) | (over & 255);
      typedef int16_t S4 __attribute__((vector_size(8)));
      const S4 out4 = __builtin_convertvector(sum, S4);
      std::memcpy(to + o, &out4, sizeof out4);
    }
  }
}

// What changed in the layer since it was last taken, brought to the clip's pixels: between its own, by how near each is
// (as the phone's GPU reads it).
void ClipPicture::take_layer(const PictureLayer &l) {
  if (_layer_w != l.width || _layer_h != l.height) {
    _layer_w = l.width, _layer_h = l.height;
    _layer_px.assign(size_t(_layer_w) * _layer_h * 4, 0);
    const auto between = [](int from, int to) {
      std::vector<Between> b(to);
      for (int o = 0; o < to; o++) {
        const double at = std::clamp((o + 0.5) * from / to - 0.5, 0.0, double(from - 1));
        b[o].at = std::min(static_cast<int>(at), std::max(from - 2, 0));
        b[o].second = static_cast<int>(std::lround((at - b[o].at) * 256));
      }
      return b;
    };
    _across = between(_layer_w, _out_w);
    _down = between(_layer_h, _in_h);
    for (auto &p : _laid) p.assign(size_t(_out_w) * _in_h, 0);
    _spans.assign(_in_h, {});
  }
  std::vector<uint8_t> moved(_layer_h, 0);
  bool any = false;
  l.changes(_seen, [&](int lo, int hi, const uint8_t *px) {
    std::memcpy(_layer_px.data() + size_t(lo) * _layer_w * 4, px, size_t(hi - lo) * _layer_w * 4);
    std::fill(moved.begin() + lo, moved.begin() + hi, uint8_t(1));
    any = true;
  });
  if (!any) return;
  const size_t stride = size_t(_layer_w) * 4;
  for (int row = 0; row < _in_h; row++) {
    const int y0 = _down[row].at, y1 = std::min(y0 + 1, _layer_h - 1), fy = _down[row].second;
    if (!moved[y0] && !moved[y1]) continue;
    const uint8_t *a = _layer_px.data() + y0 * stride, *b = _layer_px.data() + y1 * stride;
    Span span{_out_w, 0};
    int16_t *to[4];
    for (int c = 0; c < 4; c++) to[c] = _laid[c].data() + size_t(row) * _out_w;
    for (int o = 0; o < _out_w; o++) {
      const int x0 = _across[o].at * 4, x1 = std::min(x0 + 4, (_layer_w - 1) * 4), fx = _across[o].second;
      uint32_t here[4];
      std::memcpy(here, a + x0, 4), std::memcpy(here + 1, a + x1, 4);
      std::memcpy(here + 2, b + x0, 4), std::memcpy(here + 3, b + x1, 4);
      if (!(here[0] | here[1] | here[2] | here[3])) {
        for (auto *t : to) t[o] = 0;
        continue;
      }
      for (int c = 0; c < 4; c++) {
        const int top = a[x0 + c] * (256 - fx) + a[x1 + c] * fx, low = b[x0 + c] * (256 - fx) + b[x1 + c] * fx;
        to[c][o] = static_cast<int16_t>((top * (256 - fy) + low * fy + (1 << 15)) >> 16);
      }
      span.from = std::min(span.from, o), span.to = o + 1;
    }
    _spans[row] = span.to ? span : Span{};
  }
}

void ClipPicture::lay_on(int row, Rgb &line) const {
  const Span s = _spans[row];
  if (s.from >= s.to) return;
  const int16_t *__restrict alpha = _laid[3].data() + size_t(row) * _out_w;
  for (int c = 0; c < 3; c++) {
    const int16_t *__restrict l = _laid[c].data() + size_t(row) * _out_w;
    int16_t *__restrict to = line.c[c].data() + kPad;
    for (int x = s.from; x < s.to; x++)
      to[x] = static_cast<int16_t>(std::min(by_255(to[x] * (255 - alpha[x])) + l[x], 255));
  }
}

void ClipPicture::make(const uint8_t *rgbx, const std::shared_ptr<const PictureLayer> &layer, uint8_t *nv12) {
  if (layer != _layer) {
    _layer = layer;
    _seen = 0;
  }
  if (_layer) take_layer(*_layer);
  const Matrix m = _bt709 ? kBt709 : kBt601;
  uint8_t *uv = nv12 + size_t(_out_w) * _out_h;
  for (int y = 0; y < _out_h; y += 2) {
    for (int i = 0; i < 2; i++) {
      line(rgbx, _first_row + y + i, _two[i]);
      if (_layer) lay_on(_first_row + y + i, _two[i]);
      const auto &c = _two[i].c;
      luma(m, c[0].data() + kPad, c[1].data() + kPad, c[2].data() + kPad, _out_w, nv12 + size_t(y + i) * _out_w);
    }
    for (int c = 0; c < 3; c++) {
      int16_t *a = _two[0].c[c].data() + kPad, *b = _two[1].c[c].data() + kPad;
      a[-1] = a[0], b[-1] = b[0];
      sum_lines(a, b, _out_w / 2, _sums[c].data());
    }
    colour(m, _sums[0].data(), _sums[1].data(), _sums[2].data(), _out_w / 2, uv + size_t(y / 2) * _out_w);
  }
}

}  // namespace kp::desk
