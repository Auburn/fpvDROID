// fpvDROID desktop: what every Display is to draw (display.h compose_reference), a pixel at a time and in plain
// arithmetic. These are the rules, and the shaders follow them:
//
// - A pixel belongs to the picture (or the card) when its middle lies in its rectangle, and to the stage when it lies
//   between the clip's edges, each rounded to the nearest whole pixel (native/render/video_renderer.cpp's scissor).
// - An image is sampled with the filter of video_renderer.cpp, Catmull-Rom over 12 of its 16 texels (the four corners,
//   1/64 of the whole at most, are left out), where it is as large as its texels or larger in either direction; one
//   that is smaller in both is sampled with the plain linear filter. An analog picture is 720 x 484 and shown 4:3: in a
//   window 500 lines high it is narrower than it was and yet taller, and its lines are what a softer filter would blur.
// - The picture's adjustments (native/render/picture_adjust.h adjust_pixel) are on the picture as sampled, before the
//   layer lies on it: sharpened, the four beside it are the plain linear filter's a texel away each way (as on the phone,
//   video_renderer.cpp). Not on the card.
// - The layer (linear filter) lies on the picture, and is dimmed and faded with it.
// - card * (1 - gain) + picture * gain * bright; black where neither is; the menu's image over all of that, pixel on
//   pixel. No picture at all counts as gain 0.
// - Bytes are taken as they are: nothing is turned into linear light and back.
#include <algorithm>
#include <array>
#include <cmath>

#include "display.h"

namespace kp::desk {

namespace {

struct Colour {
  double v[4] = {0, 0, 0, 0};
  void add(const Colour &o, double k) {
    for (int i = 0; i < 4; i++) v[i] += o.v[i] * k;
  }
};

// Texel (x, y); beyond the edges, the edge's.
Colour texel(const Pixels &p, int x, int y) {
  const uint8_t *t = p.px + (size_t(std::clamp(y, 0, p.height - 1)) * p.width + std::clamp(x, 0, p.width - 1)) * 4;
  return {{t[0] / 255., t[1] / 255., t[2] / 255., t[3] / 255.}};
}

// (u, v): the place in the image, 0 .. 1 from its top left
Colour linear(const Pixels &p, double u, double v) {
  const double x = u * p.width - 0.5, y = v * p.height - 0.5, x0 = std::floor(x), y0 = std::floor(y);
  const double fx = x - x0, fy = y - y0;
  Colour c;
  for (int j = 0; j < 2; j++)
    for (int i = 0; i < 2; i++)
      c.add(texel(p, int(x0) + i, int(y0) + j), (i ? fx : 1 - fx) * (j ? fy : 1 - fy));
  return c;
}

std::array<double, 4> catmull_rom(double f) {
  return {f * (-0.5 + f * (1 - 0.5 * f)), 1 + f * f * (-2.5 + 1.5 * f), f * (0.5 + f * (2 - 1.5 * f)),
          f * f * (-0.5 + 0.5 * f)};
}

Colour cubic(const Pixels &p, double u, double v) {
  const double x = u * p.width - 0.5, y = v * p.height - 0.5, x0 = std::floor(x), y0 = std::floor(y);
  const auto wx = catmull_rom(x - x0), wy = catmull_rom(y - y0);
  Colour c;
  double sum = 0;
  for (int j = 0; j < 4; j++)
    for (int i = 0; i < 4; i++) {
      if ((i == 0 || i == 3) && (j == 0 || j == 3)) continue;
      const double w = wx[i] * wy[j];
      c.add(texel(p, int(x0) + i - 1, int(y0) + j - 1), w);
      sum += w;
    }
  for (double &k : c.v) k = std::clamp(k / sum, 0., 1.);
  return c;
}

bool usable(const Pixels &p) { return p.px && p.width > 0 && p.height > 0; }

}  // namespace

void compose_reference(const Composition &c, const Pixels &picture, const Pixels &layer, const Pixels &card,
                       const Pixels &ui, std::vector<uint8_t> &rgbx) {
  const int w = std::max(c.width, 0), h = std::max(c.height, 0);
  rgbx.assign(size_t(w) * h * 4, 255);
  const double gain = usable(picture) ? std::clamp(c.gain, 0.f, 1.f) : 0.;
  const double picture_level = gain * std::clamp(c.bright, 0.f, 1.f), card_level = 1 - gain;
  const long clip_x0 = std::lround(c.clip.x), clip_x1 = std::lround(c.clip.x + c.clip.w);
  const long clip_y0 = std::lround(c.clip.y), clip_y1 = std::lround(c.clip.y + c.clip.h);
  const AdjustTerms adjust = adjust_terms(c.adjust);

  // what image `p`, laid out over r, has at the middle of a pixel; false: it does not reach there
  const auto sample = [](const Pixels &p, const Rect &r, double x, double y, Colour &out, double *u, double *v) {
    if (!usable(p) || r.w <= 0 || r.h <= 0) return false;
    if (x < r.x || y < r.y || x >= r.x + r.w || y >= r.y + r.h) return false;
    *u = (x - r.x) / r.w, *v = (y - r.y) / r.h;
    out = r.w >= p.width || r.h >= p.height ? cubic(p, *u, *v) : linear(p, *u, *v);
    return true;
  };

  for (int y = 0; y < h; y++)
    for (int x = 0; x < w; x++) {
      Colour out;
      if (x >= clip_x0 && x < clip_x1 && y >= clip_y0 && y < clip_y1) {
        Colour s;
        double u = 0, v = 0;
        if (card_level > 0 && sample(card, c.card, x + 0.5, y + 0.5, s, &u, &v)) out.add(s, card_level);
        if (gain > 0 && sample(picture, c.picture, x + 0.5, y + 0.5, s, &u, &v)) {
          if (adjust.on) {
            Rgb around{};
            if (adjust.sharpen > 0) {
              const double du = 1. / picture.width, dv = 1. / picture.height;
              Colour mean;
              for (const Colour &n : {linear(picture, u - du, v), linear(picture, u + du, v), linear(picture, u, v - dv),
                                      linear(picture, u, v + dv)})
                mean.add(n, 0.25);
              for (int i = 0; i < 3; i++) around[i] = static_cast<float>(mean.v[i]);
            }
            const Rgb a = adjust_pixel(adjust, {float(s.v[0]), float(s.v[1]), float(s.v[2])}, around);
            for (int i = 0; i < 3; i++) s.v[i] = a[i];
          }
          if (usable(layer)) {
            const Colour l = linear(layer, u, v);
            for (int i = 0; i < 3; i++) s.v[i] = s.v[i] * (1 - l.v[3]) + l.v[i];
          }
          out.add(s, picture_level);
        }
      }
      if (c.ui && usable(ui) && x < ui.width && y < ui.height) {
        const Colour over = texel(ui, x, y);
        for (int i = 0; i < 3; i++) out.v[i] = out.v[i] * (1 - over.v[3]) + over.v[i];
      }
      uint8_t *px = rgbx.data() + (size_t(y) * w + x) * 4;
      for (int i = 0; i < 3; i++) px[i] = static_cast<uint8_t>(std::clamp(out.v[i], 0., 1.) * 255 + 0.5);
    }
}

}  // namespace kp::desk
