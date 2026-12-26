#include "raster.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "imgui.h"

namespace kp::desk {
namespace {

// ------------------------------------------------------------------------------------------------ places
// A GPU's rules, so that shapes that share an edge neither overlap nor leave a gap: corners are rounded to 1/256 of a
// pixel, a pixel belongs to a shape if its middle is inside, and a middle right on an edge belongs to the shape it is the
// left or the top edge of. From there on everything is in whole numbers, and exact.
constexpr int kOne = 256, kHalf = 128;

int whole_below(float v) {  // (std::floor is a call where the compiler may not count on SSE 4.1)
  const int i = static_cast<int>(v);
  return i - (v < static_cast<float>(i));
}
int snap(float v) { return whole_below(std::clamp(v, -30000.f, 30000.f) * kOne + 0.5f); }
// The first pixel whose middle is at or past v
int first_px(int v) { return (v - kHalf + kOne - 1) >> 8; }

struct Pt {
  int x, y;
};

// One edge walked down, a row of pixels at a time: the first pixel at or right of it in each row.
struct Edge {
  int64_t q = 0, r = 0, step_q = 0, step_r = 0, d = 1;
  int end = 0;  // the first row below it

  void begin(Pt a, Pt b, int row) {  // a above b; row: the first wanted, not above the edge's first
    const int64_t dx = b.x - a.x, dy = b.y - a.y;
    d = dy * kOne;
    const int64_t n = (static_cast<int64_t>(a.x) - kHalf) * dy + (static_cast<int64_t>(row) * kOne + kHalf - a.y) * dx;
    floor_div(n + d - 1, d, q, r);  // (rounded up)
    floor_div(dx * kOne, d, step_q, step_r);
    end = first_px(b.y);
  }
  int x() const { return static_cast<int>(q); }
  void down() {
    q += step_q;
    r += step_r;
    if (r >= d) {
      r -= d;
      q++;
    }
  }
  static void floor_div(int64_t n, int64_t by, int64_t &quot, int64_t &rest) {
    quot = n / by;
    rest = n % by;
    if (rest < 0) {
      rest += by;
      quot--;
    }
  }
};

// The rows of a shape whose outline goes down twice and no more (every triangle, every rounded box): span(y, x0, x1) for
// each row of it inside `in`.
template <class Span> void walk(const Pt *p, int n, const RectI &in, Span &&span) {
  int top = 0, low = p[0].y;
  for (int i = 1; i < n; i++) {
    if (p[i].y < p[top].y) top = i;
    low = std::max(low, p[i].y);
  }
  int y = std::max(first_px(p[top].y), in.y0);
  const int y1 = std::min(first_px(low), in.y1);
  Edge e[2];
  int at[2] = {top, top};
  const int way[2] = {1, n - 1};
  const auto take = [&](int side) {  // the next edge down this side that reaches row y
    for (int left = n; left > 0; left--) {
      const int from = at[side], to = (from + way[side]) % n;
      at[side] = to;
      if (p[to].y > p[from].y && first_px(p[to].y) > y) {
        e[side].begin(p[from], p[to], y);
        return;
      }
    }
    e[side].end = y1;
  };
  if (y >= y1) return;
  take(0);
  take(1);
  for (; y < y1; y++) {
    if (y >= e[0].end) take(0);
    if (y >= e[1].end) take(1);
    const int a = e[0].x(), b = e[1].x();
    const int x0 = std::max(std::min(a, b), in.x0), x1 = std::min(std::max(a, b), in.x1);
    if (x0 < x1) span(y, x0, x1);
    e[0].down();
    e[1].down();
  }
}

// ------------------------------------------------------------------------------------------------ colours
uint32_t div255(uint32_t v) {  // rounded; right for all up to 255 * 255
  v += 128;
  return (v + (v >> 8)) >> 8;
}

// A colour laid over what is there, which is multiplied by its alpha: rounded once, as a GPU does. Two channels at a time,
// 16 bits each: none carries into the next.
uint32_t lay(uint32_t c, uint32_t a, uint32_t under) {
  const uint32_t k = 255 - a;
  c |= 0xff000000u;
  uint32_t even = (c & 0x00ff00ff) * a + (under & 0x00ff00ff) * k + 0x00800080;
  uint32_t odd = (c >> 8 & 0x00ff00ff) * a + (under >> 8 & 0x00ff00ff) * k + 0x00800080;
  even = (even + (even >> 8 & 0x00ff00ff)) >> 8 & 0x00ff00ff;
  odd = (odd + (odd >> 8 & 0x00ff00ff)) & 0xff00ff00;
  return even | odd;
}
uint32_t lay(uint32_t c, uint32_t under) { return lay(c, c >> 24, under); }

// The loops below are over bytes, and written so that the compiler makes vectors of them.
void fill_span(uint32_t *d, int n, uint32_t c) {
  const uint32_t a = c >> 24;
  if (a == 255) {
    std::fill_n(d, n, c);
    return;
  }
  if (!a) return;
  uint16_t add[32];
  for (int b = 0; b < 32; b++) add[b] = static_cast<uint16_t>(((c | 0xff000000u) >> (b % 4 * 8) & 255) * a + 128);
  const uint16_t k = static_cast<uint16_t>(255 - a);
  int i = 0;
  for (; i + 8 <= n; i += 8) {
    uint8_t *p = reinterpret_cast<uint8_t *>(d + i);
    for (int b = 0; b < 32; b++) {
      const uint16_t v = static_cast<uint16_t>(p[b] * k + add[b]);
      p[b] = static_cast<uint8_t>(static_cast<uint16_t>(v + (v >> 8)) >> 8);
    }
  }
  for (; i < n; i++) d[i] = lay(c, a, d[i]);
}

// n pixels of colour c, each as opaque as `cover` says; n is a multiple of 4
void cover_span(uint32_t *d, int n, uint32_t c, const uint8_t *cover) {
  for (int i = 0; i < n; i += 4) {
    uint32_t four;
    std::memcpy(&four, cover + i, 4);
    if (!four) continue;
    uint8_t a[16];
    uint8_t *p = reinterpret_cast<uint8_t *>(d + i);
    for (int b = 0; b < 16; b++) a[b] = cover[i + b / 4];
    for (int b = 0; b < 16; b++) {
      const uint16_t of = static_cast<uint16_t>((c | 0xff000000u) >> (b % 4 * 8) & 255);
      const uint16_t v = static_cast<uint16_t>(of * a[b] + p[b] * (255 - a[b]) + 128);
      p[b] = static_cast<uint8_t>(static_cast<uint16_t>(v + (v >> 8)) >> 8);
    }
  }
}

// ------------------------------------------------------------------------------------------------ textures
// A texture as the GPU reads it: linear between the middles of the four texels around, its edge going on outside.
struct Texture {
  const uint8_t *px = nullptr;
  int w = 0, h = 0, bytes = 1;

  explicit Texture(const ImTextureData *t) {
    if (t && t->Pixels) {
      px = t->Pixels;
      w = t->Width;
      h = t->Height;
      bytes = t->BytesPerPixel;
    }
  }
  uint32_t texel(int x, int y) const {
    const uint8_t *p = px + (static_cast<size_t>(std::clamp(y, 0, h - 1)) * w + std::clamp(x, 0, w - 1)) * bytes;
    if (bytes == 1) return 0x00ffffffu | static_cast<uint32_t>(*p) << 24;
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
  }
  uint32_t at(float u, float v) const {
    if (!px) return 0xffffffffu;
    const float x = u * w - 0.5f, y = v * h - 0.5f;
    const int x0 = whole_below(x), y0 = whole_below(y);
    const uint32_t wx = static_cast<uint32_t>((x - x0) * 256 + 0.5f), wy = static_cast<uint32_t>((y - y0) * 256 + 0.5f);
    const uint32_t t00 = texel(x0, y0), t10 = texel(x0 + 1, y0), t01 = texel(x0, y0 + 1), t11 = texel(x0 + 1, y0 + 1);
    uint32_t out = 0;
    for (int s = 0; s < 32; s += 8) {
      const uint32_t up = (t00 >> s & 255) * (256 - wx) + (t10 >> s & 255) * wx;
      const uint32_t low = (t01 >> s & 255) * (256 - wx) + (t11 >> s & 255) * wx;
      out |= (up * (256 - wy) + low * wy + 32768) >> 16 << s;
    }
    return out;
  }
};

uint32_t times(uint32_t a, uint32_t b) {  // colour by colour
  uint32_t out = 0;
  for (int s = 0; s < 32; s += 8) out |= div255((a >> s & 255) * (b >> s & 255)) << s;
  return out;
}

bool same_place(const ImVec2 &a, const ImVec2 &b) { return a.x == b.x && a.y == b.y; }

// ------------------------------------------------------------------------------------------------ shapes
struct Target {
  uint32_t *px;
  int stride;  // in pixels
  uint32_t *at(int x, int y) const { return px + static_cast<ptrdiff_t>(y) * stride + x; }
};

// Two triangles that make an upright box of one colour, corners a b c d in turn. False: they are not that.
bool is_box(const ImDrawVert &a, const ImDrawVert &b, const ImDrawVert &c, const ImDrawVert &d) {
  return a.pos.y == b.pos.y && b.pos.x == c.pos.x && c.pos.y == d.pos.y && d.pos.x == a.pos.x && a.col == b.col &&
         a.col == c.col && a.col == d.col && a.uv.y == b.uv.y && b.uv.x == c.uv.x && c.uv.y == d.uv.y &&
         d.uv.x == a.uv.x;
}

// The rows of a glyph: alpha only, and the texture's lines level with the image's.
void glyph(const Target &to, const Texture &tex, uint32_t col, int x0, int y0, int x1, int y1, float u, float v,
           float du, float dv) {
  // where the first pixel reads, in 1/65536 of a texel, and how far on the next
  const int64_t ux = std::llround((static_cast<double>(u) * tex.w - 0.5) * 65536),
                ustep = std::llround(static_cast<double>(du) * tex.w * 65536);
  const int n = x1 - x0;
  const uint32_t ca = col >> 24;
  const bool inside =
      ux >= 0 && ux + ustep * (n - 1) >= 0 && (ux >> 16) + 1 < tex.w && ((ux + ustep * (n - 1)) >> 16) + 1 < tex.w;
  uint8_t cover[256 + 4];
  for (int y = y0; y < y1; y++) {
    const float ty = (v + dv * (y - y0)) * tex.h - 0.5f, fy = std::floor(ty);
    const uint32_t wy = static_cast<uint32_t>((ty - fy) * 256 + 0.5f);
    const uint8_t *t0 = tex.px + static_cast<size_t>(std::clamp(static_cast<int>(fy), 0, tex.h - 1)) * tex.w;
    const uint8_t *t1 = tex.px + static_cast<size_t>(std::clamp(static_cast<int>(fy) + 1, 0, tex.h - 1)) * tex.w;
    uint32_t *d = to.at(x0, y);
    for (int from = 0; from < n; from += 256) {
      const int m = std::min(n - from, 256);
      if (inside && (ustep == 4 * 65536 || ustep == 2 * 65536 || ustep == 65536)) {
        // the usual: a glyph is kept so many times as wide as it is shown, and all its pixels read alike far between two
        const int k = static_cast<int>(ustep >> 16);
        const uint8_t *p0 = t0 + (ux >> 16) + k * from, *p1 = t1 + (ux >> 16) + k * from;
        const uint32_t wx = ((ux & 0xffff) + 128) >> 8;
        if (wy == 0) {
          for (int i = 0; i < m; i++)
            cover[i] = static_cast<uint8_t>((p0[k * i] * (256 - wx) + p0[k * i + 1] * wx + 128) >> 8);
        } else {
          for (int i = 0; i < m; i++)
            cover[i] = static_cast<uint8_t>(((p0[k * i] * (256 - wx) + p0[k * i + 1] * wx) * (256 - wy) +
                                             (p1[k * i] * (256 - wx) + p1[k * i + 1] * wx) * wy + 32768) >>
                                            16);
        }
      } else {
        for (int i = 0; i < m; i++) {
          const int64_t ut = ux + ustep * (from + i);
          const int a = std::clamp(static_cast<int>(ut >> 16), 0, tex.w - 1),
                    b = std::clamp(static_cast<int>(ut >> 16) + 1, 0, tex.w - 1);
          const uint32_t wx = ((ut & 0xffff) + 128) >> 8;
          cover[i] = static_cast<uint8_t>(
              ((t0[a] * (256 - wx) + t0[b] * wx) * (256 - wy) + (t1[a] * (256 - wx) + t1[b] * wx) * wy + 32768) >> 16);
        }
      }
      if (ca != 255)
        for (int i = 0; i < m; i++) cover[i] = static_cast<uint8_t>(div255(cover[i] * ca));
      const int fours = (m + 3) & ~3;
      if (x0 + from + fours <= to.stride) {  // (a little past its end, where it covers nothing)
        for (int i = m; i < fours; i++) cover[i] = 0;
        cover_span(d + from, fours, col, cover);
      } else {
        for (int i = 0; i < m; i++) d[from + i] = lay(col, cover[i], d[from + i]);
      }
    }
  }
}

void box(const Target &to, const Texture &tex, const ImDrawVert &a, const ImDrawVert &c, const RectI &in) {
  int ax = snap(a.pos.x), ay = snap(a.pos.y), cx = snap(c.pos.x), cy = snap(c.pos.y);
  if (ax == cx || ay == cy) return;
  float u0 = a.uv.x, v0 = a.uv.y, u1 = c.uv.x, v1 = c.uv.y;
  if (ax > cx) std::swap(ax, cx), std::swap(u0, u1);
  if (ay > cy) std::swap(ay, cy), std::swap(v0, v1);
  const int x0 = std::max(first_px(ax), in.x0), x1 = std::min(first_px(cx), in.x1);
  const int y0 = std::max(first_px(ay), in.y0), y1 = std::min(first_px(cy), in.y1);
  if (x0 >= x1 || y0 >= y1) return;
  if (u0 == u1 && v0 == v1) {
    const uint32_t src = times(a.col, tex.at(u0, v0));
    for (int y = y0; y < y1; y++) fill_span(to.at(x0, y), x1 - x0, src);
    return;
  }
  const float du = (u1 - u0) / (cx - ax) * kOne, dv = (v1 - v0) / (cy - ay) * kOne;
  const float u = u0 + du * (x0 + 0.5f - ax / 256.f), v = v0 + dv * (y0 + 0.5f - ay / 256.f);
  if (tex.px && tex.bytes == 1) {
    glyph(to, tex, a.col, x0, y0, x1, y1, u, v, du, dv);
    return;
  }
  for (int y = y0; y < y1; y++) {
    uint32_t *d = to.at(x0, y);
    for (int x = x0; x < x1; x++, d++) *d = lay(times(a.col, tex.at(u + du * (x - x0), v + dv * (y - y0))), *d);
  }
}

// Something that runs evenly over a triangle: its value at a pixel's middle.
struct Slope {
  float at = 0, dx = 0, dy = 0;
  float operator()(float x, float y) const { return at + dx * x + dy * y; }
};

void triangle(const Target &to, const Texture &tex, const ImDrawVert &a, const ImDrawVert &b, const ImDrawVert &c,
              const RectI &in) {
  const Pt p[3] = {{snap(a.pos.x), snap(a.pos.y)}, {snap(b.pos.x), snap(b.pos.y)}, {snap(c.pos.x), snap(c.pos.y)}};
  const int64_t area = static_cast<int64_t>(p[1].x - p[0].x) * (p[2].y - p[0].y) -
                       static_cast<int64_t>(p[2].x - p[0].x) * (p[1].y - p[0].y);
  if (!area) return;
  const bool one_texel = same_place(a.uv, b.uv) && same_place(a.uv, c.uv);
  const uint32_t t = one_texel ? tex.at(a.uv.x, a.uv.y) : 0xffffffffu;
  if (one_texel && a.col == b.col && a.col == c.col) {
    const uint32_t src = times(a.col, t);
    if (src >> 24) walk(p, 3, in, [&](int y, int x0, int x1) { fill_span(to.at(x0, y), x1 - x0, src); });
    return;
  }
  // from the first corner's place, so that the numbers stay small
  const float ox = p[0].x / 256.f - 0.5f, oy = p[0].y / 256.f - 0.5f;
  const float x1 = (p[1].x - p[0].x) / 256.f, y1 = (p[1].y - p[0].y) / 256.f, x2 = (p[2].x - p[0].x) / 256.f,
              y2 = (p[2].y - p[0].y) / 256.f;
  const float over_area = 1 / (x1 * y2 - x2 * y1);
  const auto slope = [&](float va, float vb, float vc) {
    return Slope{va, ((vb - va) * y2 - (vc - va) * y1) * over_area, ((vc - va) * x1 - (vb - va) * x2) * over_area};
  };
  const auto part = [](uint32_t col, int shift) { return static_cast<float>(col >> shift & 255); };
  const auto whole = [](float v) { return static_cast<uint32_t>(std::clamp(v, 0.f, 255.f) + 0.5f); };
  const Slope alpha = slope(part(a.col, 24), part(b.col, 24), part(c.col, 24));
  const bool one_colour = ((a.col ^ b.col) & 0xffffff) == 0 && ((a.col ^ c.col) & 0xffffff) == 0;
  if (one_texel && one_colour) {  // the soft edges of all shapes: only the alpha runs out
    const uint32_t col = times(a.col | 0xff000000u, t);
    const float ta = (t >> 24) / 255.f;
    walk(p, 3, in, [&](int y, int from, int to_x) {
      uint32_t *d = to.at(from, y);
      const float start = alpha(from - ox, y - oy);
      for (int i = 0; i < to_x - from; i++) d[i] = lay(col, whole((start + alpha.dx * i) * ta), d[i]);
    });
    return;
  }
  const Slope u = slope(a.uv.x, b.uv.x, c.uv.x), v = slope(a.uv.y, b.uv.y, c.uv.y);
  if (a.col == b.col && a.col == c.col && a.uv.y == b.uv.y && a.uv.y == c.uv.y && tex.px && tex.bytes == 1) {
    // a line: ImGui has its soft edges drawn across a strip of the glyphs' texture, all along at the same height in it
    const uint32_t ca = a.col >> 24;
    const float ty = a.uv.y * tex.h - 0.5f;
    const int row = whole_below(ty);
    const uint8_t *t0 = tex.px + static_cast<size_t>(std::clamp(row, 0, tex.h - 1)) * tex.w;
    const uint8_t *t1 = tex.px + static_cast<size_t>(std::clamp(row + 1, 0, tex.h - 1)) * tex.w;
    const float wy = ty - row;
    const Slope across{u.at * tex.w - 0.5f, u.dx * tex.w, u.dy * tex.w};
    const auto cover = [&](float tx) {
      const int l = whole_below(tx), l0 = std::clamp(l, 0, tex.w - 1), l1 = std::clamp(l + 1, 0, tex.w - 1);
      const float wx = tx - l;
      const float c = (t0[l0] * (1 - wx) + t0[l1] * wx) * (1 - wy) + (t1[l0] * (1 - wx) + t1[l1] * wx) * wy;
      return div255(static_cast<uint32_t>(c + 0.5f) * ca);
    };
    const int left = std::max(std::min({p[0].x, p[1].x, p[2].x}) / kOne - 1, in.x0),
              right = std::min(std::max({p[0].x, p[1].x, p[2].x}) / kOne + 2, in.x1);
    const int high = (std::max({p[0].y, p[1].y, p[2].y}) - std::min({p[0].y, p[1].y, p[2].y})) / kOne + 1;
    constexpr float kSame = 1 / 512.f;  // of a texel: less than a step of the alpha
    // the long sides of a frame: along a level one all pixels are alike, down an upright one all rows
    if (std::fabs(across.dx) * (right - left) < kSame) {
      walk(p, 3, in, [&](int y, int from, int to_x) {
        fill_span(to.at(from, y), to_x - from, (a.col & 0xffffff) | cover(across(from - ox, y - oy)) << 24);
      });
    } else if (std::fabs(across.dy) * high < kSame && right - left <= 32 && right > left) {
      uint32_t of[32];
      for (int x = left; x < right; x++) of[x - left] = cover(across(x - ox, 0));
      walk(p, 3, in, [&](int y, int from, int to_x) {
        uint32_t *d = to.at(0, y);
        for (int x = from; x < to_x; x++) d[x] = lay(a.col, of[x - left], d[x]);
      });
    } else {
      walk(p, 3, in, [&](int y, int from, int to_x) {
        uint32_t *d = to.at(from, y);
        const float start = across(from - ox, y - oy);
        for (int i = 0; i < to_x - from; i++)
          if (const uint32_t c = cover(start + across.dx * i)) d[i] = lay(a.col, c, d[i]);
      });
    }
    return;
  }
  const Slope red = slope(part(a.col, 0), part(b.col, 0), part(c.col, 0)),
              green = slope(part(a.col, 8), part(b.col, 8), part(c.col, 8)),
              blue = slope(part(a.col, 16), part(b.col, 16), part(c.col, 16));
  // a shade that runs down only (a page's faded edge) has one colour a row
  const bool level =
      one_texel && std::fabs(alpha.dx) + std::fabs(red.dx) + std::fabs(green.dx) + std::fabs(blue.dx) < 1e-5f;
  walk(p, 3, in, [&](int y, int from, int to_x) {
    uint32_t *d = to.at(from, y);
    const auto colour = [&](int x) {
      const float px = x - ox, py = y - oy;
      const uint32_t col =
          whole(red(px, py)) | whole(green(px, py)) << 8 | whole(blue(px, py)) << 16 | whole(alpha(px, py)) << 24;
      return times(col, one_texel ? t : tex.at(u(px, py), v(px, py)));
    };
    if (level) {
      fill_span(d, to_x - from, colour(from));
      return;
    }
    for (int x = from; x < to_x; x++, d++) *d = lay(colour(x), *d);
  });
}

// How many of the triangles from idx on are one fan of one plain colour (the inside of a rounded box or a disc), whose
// outline goes down twice and no more: it can then be filled a row at a time. Its corners go into `out`. 0: no fan.
constexpr int kFanCorners = 200;
int fan(const ImDrawIdx *idx, uint32_t left, const ImDrawVert *vtx, Pt *out) {
  if (left < 6 || idx[3] != idx[0] || idx[4] != idx[2]) return 0;
  const ImDrawVert &hub = vtx[idx[0]];
  int n = 0;
  const auto add = [&](const ImDrawVert &v) {
    out[n++] = {snap(v.pos.x), snap(v.pos.y)};
    return v.col == hub.col && same_place(v.uv, hub.uv);
  };
  if (!add(hub) || !add(vtx[idx[1]])) return 0;
  int triangles = 0, way = 0;
  for (uint32_t i = 0; i + 3 <= left && n < kFanCorners; i += 3) {
    if (idx[i] != idx[0] || (i && idx[i + 1] != idx[i - 1])) break;
    if (!add(vtx[idx[i + 2]])) {
      n--;
      break;
    }
    // every triangle has to turn the same way round, or they do not lie side by side
    const Pt a = out[0], b = out[n - 2], c = out[n - 1];
    const int64_t area = static_cast<int64_t>(b.x - a.x) * (c.y - a.y) - static_cast<int64_t>(c.x - a.x) * (b.y - a.y);
    const int turn = (area > 0) - (area < 0);
    if (turn && way && turn != way) {
      n--;
      break;
    }
    if (turn) way = turn;
    triangles++;
  }
  if (triangles < 2) return 0;
  int turns = 0, last = 0;
  for (int i = 0; i < 2 * n; i++) {  // twice round: the first time finds which way it goes at the start
    const int dy = out[(i + 1) % n].y - out[i % n].y;
    const int now = (dy > 0) - (dy < 0);
    if (!now) continue;
    if (i >= n && now != last) turns++;
    last = now;
  }
  return turns <= 2 ? triangles : 0;
}

// ------------------------------------------------------------------------------------------------ comparing
uint64_t mix(uint64_t h, uint64_t v) {
  h = (h ^ v) * 0x9e3779b97f4a7c15ull;
  return h ^ h >> 32;
}

uint64_t hash_bytes(uint64_t h, const void *from, size_t bytes) {
  const uint8_t *p = static_cast<const uint8_t *>(from);
  uint64_t v;
  if (bytes >= 40) {  // four sums side by side: the processor waits for none of them
    uint64_t four[4] = {h, h + 1, h + 2, h + 3}, w[4];
    for (; bytes >= 32; p += 32, bytes -= 32) {
      std::memcpy(w, p, 32);
      for (int i = 0; i < 4; i++) four[i] = mix(four[i], w[i]);
    }
    h = mix(mix(mix(four[0], four[1]), four[2]), four[3]);
  }
  for (; bytes >= 8; p += 8, bytes -= 8) {
    std::memcpy(&v, p, 8);
    h = mix(h, v);
  }
  if (bytes) {
    v = 0;
    std::memcpy(&v, p, bytes);
    h = mix(h, v);
  }
  return h;
}

}  // namespace

// ImGui keeps a texture's pixels itself, and they are read from there: nothing is copied. All that is left to do is to say
// that its wishes are met, and to remember what it wrote: a glyph may take the place of one that is no longer used, and the
// tiles that show it are then the same triangles, but not the same picture.
void Raster::take_textures(ImDrawData &data) {
  _fresh.clear();
  if (!data.Textures) return;
  for (ImTextureData *t : *data.Textures) {
    switch (t->Status) {
      case ImTextureStatus_WantCreate:
        t->SetTexID(static_cast<ImTextureID>(t->UniqueID + 1));  // (0 is none)
        t->SetStatus(ImTextureStatus_OK);
        _fresh.push_back({t, 0, 0, 1, 1});
        break;
      case ImTextureStatus_WantUpdates: {
        const float w = static_cast<float>(t->Width), h = static_cast<float>(t->Height);
        for (const ImTextureRect &r : t->Updates)
          _fresh.push_back({t, r.x / w, r.y / h, (r.x + r.w) / w, (r.y + r.h) / h});
        t->SetStatus(ImTextureStatus_OK);
        break;
      }
      case ImTextureStatus_WantDestroy:
        t->SetTexID(ImTextureID_Invalid);
        t->SetStatus(ImTextureStatus_Destroyed);
        break;
      default: break;
    }
  }
}

// Whether all that is to be drawn is, byte for byte, what it was; and keeps it for the next time. (Most frames of a menu that
// is only looked at end here.)
bool Raster::same_as_before(const ImDrawData &data) {
  size_t n = 0;
  bool same = true;
  const auto keep = [&](const void *from, size_t bytes) {
    if (same && n + bytes <= _before.size() && std::memcmp(_before.data() + n, from, bytes) == 0) {
      n += bytes;
      return;
    }
    same = false;
    if (_before.size() < n + bytes) _before.resize((n + bytes) * 3 / 2);
    std::memcpy(_before.data() + n, from, bytes);
    n += bytes;
  };
  for (const ImDrawList *l : data.CmdLists) {
    const int sizes[3] = {l->CmdBuffer.Size, l->IdxBuffer.Size, l->VtxBuffer.Size};
    keep(sizes, sizeof sizes);
    for (const ImDrawCmd &c : l->CmdBuffer) {
      const struct {
        ImVec4 clip;
        const void *tex;
        unsigned vtx, idx, count;
        int called;
      } what = {c.ClipRect, c.TexRef._TexData, c.VtxOffset, c.IdxOffset, c.ElemCount, c.UserCallback != nullptr};
      keep(&what, sizeof what);
    }
    keep(l->IdxBuffer.Data, static_cast<size_t>(l->IdxBuffer.Size) * sizeof(ImDrawIdx));
    keep(l->VtxBuffer.Data, static_cast<size_t>(l->VtxBuffer.Size) * sizeof(ImDrawVert));
  }
  same = same && n == _before_bytes;
  _before_bytes = n;
  return same;
}

void Raster::mark(const Piece &p, uint64_t hash) {
  bool stale = false;
  if (!_fresh.empty() && p.tex) {
    const ImDrawVert *vtx = p.list->VtxBuffer.Data + p.vtx;
    const ImDrawIdx *idx = p.list->IdxBuffer.Data + p.idx;
    ImVec2 lo = vtx[idx[0]].uv, hi = lo;
    for (uint32_t i = 1; i < p.count; i++) {
      const ImVec2 &uv = vtx[idx[i]].uv;
      lo = {std::min(lo.x, uv.x), std::min(lo.y, uv.y)};
      hi = {std::max(hi.x, uv.x), std::max(hi.y, uv.y)};
    }
    for (const Fresh &f : _fresh)
      stale |= f.tex == p.tex && f.u0 <= hi.x && f.u1 >= lo.x && f.v0 <= hi.y && f.v1 >= lo.y;
  }
  const int c0 = p.box.x0 / kTileW, c1 = (p.box.x1 - 1) / kTileW, r1 = (p.box.y1 - 1) / kTileH;
  for (int r = p.box.y0 / kTileH; r <= r1; r++) {
    uint64_t *t = _tiles.data() + static_cast<size_t>(r) * _cols;
    for (int c = c0; c <= c1; c++) t[c] = mix(t[c], hash);
    if (stale) std::fill_n(_stale.data() + static_cast<size_t>(r) * _cols + c0, c1 - c0 + 1, uint8_t{1});
  }
}

void Raster::collect(ImDrawData &data) {
  _pieces.clear();
  const ImVec2 off = data.DisplayPos;  // (the image's top left: ImGui's main viewport is at 0, 0)
  for (const ImDrawList *list : data.CmdLists) {
    for (const ImDrawCmd &cmd : list->CmdBuffer) {
      if (cmd.UserCallback || cmd.ElemCount < 3) continue;
      const RectI clip = RectI{static_cast<int>(cmd.ClipRect.x - off.x), static_cast<int>(cmd.ClipRect.y - off.y),
                               static_cast<int>(cmd.ClipRect.z - off.x), static_cast<int>(cmd.ClipRect.w - off.y)}
                             .cut({0, 0, _w, _h});
      if (clip.empty()) continue;
      const ImTextureData *tex = cmd.TexRef._TexData;
      const ImDrawVert *vtx = list->VtxBuffer.Data + cmd.VtxOffset;
      const ImDrawIdx *idx = list->IdxBuffer.Data + cmd.IdxOffset;
      const uint64_t seed = hash_bytes(tex ? static_cast<uint64_t>(tex->UniqueID) : 0, &clip, sizeof clip);
      uint32_t from = 0, at = 0;
      while (from < cmd.ElemCount) {
        // the triangles from `from` on that share corners with those before them; and small shapes side by side
        uint32_t lo = 0, hi = 0;
        float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        uint32_t step;
        for (at = from; at + 3 <= cmd.ElemCount; at += step) {
          const uint32_t a = idx[at], b = idx[at + 1], c = idx[at + 2];
          uint32_t l = std::min({a, b, c}), h = std::max({a, b, c});
          const ImVec2 &p = vtx[a].pos, &q = vtx[b].pos, &r = vtx[c].pos;
          float ax0 = std::min({p.x, q.x, r.x}), ay0 = std::min({p.y, q.y, r.y}), ax1 = std::max({p.x, q.x, r.x}),
                ay1 = std::max({p.y, q.y, r.y});
          step = 3;
          if (at + 6 <= cmd.ElemCount && idx[at + 3] == a && idx[at + 4] == c) {  // a box's other half
            const uint32_t e = idx[at + 5];
            const ImVec2 &s = vtx[e].pos;
            l = std::min(l, e), h = std::max(h, e);
            ax0 = std::min(ax0, s.x), ay0 = std::min(ay0, s.y), ax1 = std::max(ax1, s.x), ay1 = std::max(ay1, s.y);
            step = 6;
          }
          if (at == from) {
            lo = l, hi = h, x0 = ax0, y0 = ay0, x1 = ax1, y1 = ay1;
            continue;
          }
          const float nx0 = std::min(x0, ax0), ny0 = std::min(y0, ay0), nx1 = std::max(x1, ax1),
                      ny1 = std::max(y1, ay1);
          const bool joined = l <= hi && l >= lo;
          if (!joined && (l != hi + 1 || nx1 - nx0 > kTileW || ny1 - ny0 > kTileH)) break;
          lo = std::min(lo, l), hi = std::max(hi, h), x0 = nx0, y0 = ny0, x1 = nx1, y1 = ny1;
        }
        if (at == from) break;  // (a rest of less than a triangle)
        Piece piece{list, tex, cmd.VtxOffset, cmd.IdxOffset + from, at - from, {}, clip};
        const auto px = [](float v) { return static_cast<int>(std::clamp(v, -30000.f, 30000.f)); };
        piece.box = RectI{px(x0) - 1, px(y0) - 1, px(x1) + 2, px(y1) + 2}.cut(clip);
        if (!piece.box.empty()) {
          uint64_t h = hash_bytes(seed, vtx + lo, (hi - lo + 1) * sizeof(ImDrawVert));
          // where each corner is among them, not where they all are in the list: that moves with every shape before
          uint64_t four = 0;
          int held = 0;
          for (uint32_t i = from; i < at; i++) {
            four = four << 16 | ((idx[i] - lo) & 0xffff);
            if (++held == 4) h = mix(h, four), four = 0, held = 0;
          }
          h = mix(mix(h, four), at - from);
          _pieces.push_back(piece);
          mark(piece, h);
        }
        from = at;
      }
    }
  }
}

// The tiles that differ, as few rectangles as give away little: runs of them in a row, joined with the same run in the
// row above.
void Raster::find_changed() {
  _changed.clear();
  if (_whole) {
    _changed.push_back({0, 0, _w, _h});
    return;
  }
  std::vector<RectI> open;  // of the row above, in tiles
  for (int r = 0; r < _rows; r++) {
    std::vector<RectI> now;
    for (int c = 0; c < _cols; c++) {
      const size_t i = static_cast<size_t>(r) * _cols + c;
      if (_tiles[i] == _tiles_before[i] && !_stale[i]) continue;
      if (!now.empty() && now.back().x1 == c) now.back().x1++;
      else now.push_back({c, r, c + 1, r + 1});
    }
    for (RectI &n : now) {
      for (RectI &o : open) {
        if (o.x0 != n.x0 || o.x1 != n.x1) continue;
        n.y0 = o.y0;
        o = {};
      }
    }
    for (const RectI &o : open)
      if (!o.empty()) _changed.push_back(o);
    open = std::move(now);
  }
  _changed.insert(_changed.end(), open.begin(), open.end());
  // each is a pass over the pieces here and an upload there: too many are joined, the two that lose least by it first
  while (_changed.size() > 12) {
    size_t a = 0, b = 1;
    int64_t least = INT64_MAX;
    const auto area = [](const RectI &r) { return static_cast<int64_t>(r.width()) * r.height(); };
    for (size_t i = 0; i < _changed.size(); i++) {
      for (size_t j = i + 1; j < std::min(_changed.size(), i + 8); j++) {
        const int64_t loss = area(_changed[i].with(_changed[j])) - area(_changed[i]) - area(_changed[j]);
        if (loss < least) least = loss, a = i, b = j;
      }
    }
    _changed[a] = _changed[a].with(_changed[b]);
    _changed.erase(_changed.begin() + static_cast<ptrdiff_t>(b));
  }
  for (RectI &r : _changed) r = RectI{r.x0 * kTileW, r.y0 * kTileH, r.x1 * kTileW, r.y1 * kTileH}.cut({0, 0, _w, _h});
}

void Raster::draw_piece(const Piece &p, const RectI &in) {
  const Target to{_px.data(), _w};
  const Texture tex(p.tex);
  const ImDrawVert *vtx = p.list->VtxBuffer.Data + p.vtx;
  const ImDrawIdx *idx = p.list->IdxBuffer.Data + p.idx;
  Pt corners[kFanCorners + 1];
  for (uint32_t i = 0; i < p.count;) {
    const uint32_t left = p.count - i;
    const ImDrawIdx *t = idx + i;
    if (left >= 6 && t[3] == t[0] && t[4] == t[2] && is_box(vtx[t[0]], vtx[t[1]], vtx[t[2]], vtx[t[5]])) {
      box(to, tex, vtx[t[0]], vtx[t[2]], in);
      i += 6;
      continue;
    }
    if (const int n = fan(t, left, vtx, corners)) {
      const uint32_t src = times(vtx[t[0]].col, tex.at(vtx[t[0]].uv.x, vtx[t[0]].uv.y));
      if (src >> 24) walk(corners, n + 2, in, [&](int y, int x0, int x1) { fill_span(to.at(x0, y), x1 - x0, src); });
      i += static_cast<uint32_t>(n) * 3;
      continue;
    }
    const ImDrawVert &a = vtx[t[0]], &b = vtx[t[1]], &c = vtx[t[2]];
    if (std::max({a.pos.y, b.pos.y, c.pos.y}) > in.y0 && std::min({a.pos.y, b.pos.y, c.pos.y}) < in.y1 &&
        std::max({a.pos.x, b.pos.x, c.pos.x}) > in.x0 && std::min({a.pos.x, b.pos.x, c.pos.x}) < in.x1)
      triangle(to, tex, a, b, c, in);
    i += 3;
  }
}

const std::vector<RectI> &Raster::draw(ImDrawData &data, int width, int height) {
  width = std::max(width, 0);
  height = std::max(height, 0);
  if (width != _w || height != _h) {
    _w = width;
    _h = height;
    _cols = (_w + kTileW - 1) / kTileW;
    _rows = (_h + kTileH - 1) / kTileH;
    _px.assign(static_cast<size_t>(_w) * _h, 0);
    _whole = true;
  }
  take_textures(data);
  if (same_as_before(data) && !_whole && _fresh.empty()) {
    _changed.clear();
    return _changed;
  }
  std::swap(_tiles, _tiles_before);
  _tiles.assign(static_cast<size_t>(_cols) * _rows, 0);
  _stale.assign(_tiles.size(), 0);
  _tiles_before.resize(_tiles.size());
  collect(data);
  find_changed();
  _whole = false;
  if (_w == 0 || _h == 0) _changed.clear();
  for (const RectI &r : _changed) {
    for (int y = r.y0; y < r.y1; y++) std::fill_n(_px.data() + static_cast<size_t>(y) * _w + r.x0, r.width(), 0u);
    for (const Piece &p : _pieces) {
      const RectI in = p.box.cut(r);
      if (!in.empty()) draw_piece(p, in);
    }
  }
  return _changed;
}

}  // namespace kp::desk
