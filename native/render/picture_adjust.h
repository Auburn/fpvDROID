// fpvDROID: the picture's own adjustments, as a camera's menu has them: brightness, contrast, saturation, hue, gamma and
// sharpness. Set by hand (the menu's Picture tab), the same for analog and HDZero, and applied where the picture is
// drawn: on the screen and in the DVR's clips, after the decoder, so that Auto levels (picture_levels.h) comes first and
// these on top of it. What lies over the picture and is not in it (HDZero's OSD, Frame::layer) is left as it is.
//
// No GL here: the arithmetic alone, for every place that draws the picture (render/picture_adjust_gl.h has a GLES
// shader's part; the desktop's Direct3D and Metal shaders and the web version's canvas do the same sums), and
// adjust_pixel() for the tests to hold each of them against.
//
// Per pixel, in this order, on 0..1 colour:
//   1. sharpness: c + amount * (c - the mean of the four pixels beside it)  (an unsharp mask a pixel wide)
//   2. hue and saturation: the colour's chroma (BT.601 Cb, Cr) turned by the hue's angle and scaled by the saturation;
//      its luma (Y) stays
//   3. contrast about mid grey, then brightness added
//   4. clamped to 0..1, then gamma: raised to the power
// 2 and 3 are one 3 x 3 matrix and an offset (AdjustTerms). Neutral settings change nothing, bit for bit: the shaders
// skip all of it (AdjustTerms::on).
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace kp {

// The settings, each 0 for the picture as it came. Sliders: -1..1, sharpness 0..1.
struct PictureAdjust {
  float brightness = 0;  // -1..1: kBrightnessSpan of black to white taken off (-) or added (+)
  float contrast = 0;    // -1..1: the spread about mid grey halved (-1) ... doubled (+1)
  float saturation = 0;  // -1..1: grey (-1) ... twice the colour (+1)
  float hue = 0;         // -1..1: the colour turned kHueDegrees one way or the other
  float gamma = 0;       // -1..1: the midtones darker (-) or lighter (+); black and white stay
  float sharpness = 0;   // 0..1: none ... kSharpenMax of an unsharp mask
  bool operator==(const PictureAdjust &) const = default;
  bool neutral() const { return *this == PictureAdjust{}; }
  // Each in its range (a value from a settings file or a JNI call may not be).
  PictureAdjust clamped() const {
    const auto c = [](float v, float lo) { return std::isfinite(v) ? std::clamp(v, lo, 1.f) : 0.f; };
    return {c(brightness, -1), c(contrast, -1), c(saturation, -1), c(hue, -1), c(gamma, -1), c(sharpness, 0)};
  }
};

constexpr float kBrightnessSpan = 0.25f;  // brightness at ±1: a quarter of black to white
constexpr float kContrastStops = 1;       // contrast at ±1: the spread times 2^∓1 ... 2^±1
constexpr float kHueDegrees = 90;         // hue at ±1
constexpr float kGammaStops = 1;          // gamma at ±1: the power 2^∓1 (+1: 0.5, lighter midtones)
constexpr float kSharpenMax = 1.5f;       // sharpness at 1

// What a shader takes: c' = pow(clamp(m * sharpen(c) + offset, 0, 1), power).
struct AdjustTerms {
  bool on = false;  // false: nothing to do (neutral settings)
  // column-major, as GLSL's mat3 and glUniformMatrix3fv (transpose false) take it: m[col * 3 + row]
  std::array<float, 9> m{1, 0, 0, 0, 1, 0, 0, 0, 1};
  float offset = 0;   // added to each channel (the matrix keeps grey grey, so one number does)
  float power = 1;    // gamma's exponent, after the clamp
  float sharpen = 0;  // the unsharp mask's amount (0: none, and the four pixels beside are not sampled)
};

inline AdjustTerms adjust_terms(const PictureAdjust &raw) {
  const PictureAdjust a = raw.clamped();
  AdjustTerms t;
  if (a.neutral()) return t;
  t.on = true;
  // RGB -> Y Cb Cr (BT.601, full range: Cb = (B - Y) / 1.772, Cr = (R - Y) / 1.402) and back
  constexpr double kr = 0.299, kg = 0.587, kb = 0.114, cb_s = 2 * (1 - kb), cr_s = 2 * (1 - kr);
  const double to_ycc[3][3] = {{kr, kg, kb},
                               {-kr / cb_s, -kg / cb_s, (1 - kb) / cb_s},
                               {(1 - kr) / cr_s, -kg / cr_s, -kb / cr_s}};
  const double from_ycc[3][3] = {{1, 0, cr_s}, {1, -kb * cb_s / kg, -kr * cr_s / kg}, {1, cb_s, 0}};
  // the chroma turned and scaled, the luma as it is; the contrast on all of it
  const double turn = a.hue * kHueDegrees * 3.14159265358979323846 / 180, sat = 1 + a.saturation;
  const double k = std::exp2(a.contrast * kContrastStops), cs = std::cos(turn) * sat, sn = std::sin(turn) * sat;
  const double mid[3][3] = {{1, 0, 0}, {0, cs, -sn}, {0, sn, cs}};
  double tmp[3][3], all[3][3];
  for (int r = 0; r < 3; r++)
    for (int c = 0; c < 3; c++) {
      tmp[r][c] = 0;
      for (int i = 0; i < 3; i++) tmp[r][c] += mid[r][i] * to_ycc[i][c];
    }
  for (int r = 0; r < 3; r++)
    for (int c = 0; c < 3; c++) {
      all[r][c] = 0;
      for (int i = 0; i < 3; i++) all[r][c] += from_ycc[r][i] * tmp[i][c];
      t.m[c * 3 + r] = static_cast<float>(k * all[r][c]);
    }
  t.offset = static_cast<float>(0.5 * (1 - k) + a.brightness * kBrightnessSpan);
  t.power = std::exp2(-a.gamma * kGammaStops);
  t.sharpen = a.sharpness * kSharpenMax;
  return t;
}

using Rgb = std::array<float, 3>;

// One pixel, as the shaders draw it: its colour c and the mean of the four beside it, `around` (only read with
// sharpen), both 0..1.
inline Rgb adjust_pixel(const AdjustTerms &t, Rgb c, const Rgb &around) {
  if (!t.on) return c;
  if (t.sharpen > 0)
    for (int i = 0; i < 3; i++) c[i] += t.sharpen * (c[i] - around[i]);
  Rgb o;
  for (int r = 0; r < 3; r++) {
    const float v = t.m[r] * c[0] + t.m[3 + r] * c[1] + t.m[6 + r] * c[2] + t.offset;
    o[r] = std::clamp(v, 0.f, 1.f);
    if (t.power != 1) o[r] = std::pow(o[r], t.power);
  }
  return o;
}

// A whole picture of 4 bytes a pixel (R G B X, top row first), in place: for whatever draws it on the CPU (the web
// version). The pixels beside one at an edge are taken as the edge's own (as a texture clamped to its edge has them).
// Gamma by a table of kCurveSteps (within a level of 255 of adjust_pixel), the rest as adjust_pixel has it. scratch:
// two rows' worth, kept between calls.
constexpr int kCurveSteps = 4096;
inline void adjust_picture(const AdjustTerms &t, uint8_t *px, int w, int h, std::vector<uint8_t> &scratch) {
  if (!t.on || w <= 0 || h <= 0) return;
  std::array<uint8_t, kCurveSteps + 1> curve;
  for (int i = 0; i <= kCurveSteps; i++)
    curve[i] = static_cast<uint8_t>(std::lround(std::pow(static_cast<float>(i) / kCurveSteps, t.power) * 255));
  const auto put = [&](uint8_t *to, const Rgb &c) {
    for (int r = 0; r < 3; r++) {
      const float v = t.m[r] * c[0] + t.m[3 + r] * c[1] + t.m[6 + r] * c[2] + t.offset;
      to[r] = curve[static_cast<size_t>(std::lround(std::clamp(v, 0.f, 1.f) * kCurveSteps))];
    }
  };
  const size_t row = static_cast<size_t>(w) * 4;
  if (t.sharpen <= 0) {
    for (size_t i = 0; i < row * h; i += 4) put(px + i, {px[i] / 255.f, px[i + 1] / 255.f, px[i + 2] / 255.f});
    return;
  }
  // sharpened: the rows above and below as they were before this pass changed them
  scratch.resize(row * 2);
  uint8_t *above = scratch.data(), *here = scratch.data() + row;
  std::copy_n(px, row, above);
  for (int y = 0; y < h; y++) {
    uint8_t *line = px + y * row;
    std::copy_n(line, row, here);
    const uint8_t *below = y + 1 < h ? line + row : here;
    for (int x = 0; x < w; x++) {
      const size_t i = static_cast<size_t>(x) * 4, l = x > 0 ? i - 4 : i, r = x + 1 < w ? i + 4 : i;
      Rgb c;
      for (int k = 0; k < 3; k++) {
        const float v = here[i + k] / 255.f;
        const float around = (here[l + k] + here[r + k] + above[i + k] + below[i + k]) / (4 * 255.f);
        c[k] = v + t.sharpen * (v - around);
      }
      put(line + i, c);
    }
    std::swap(above, here);
  }
}

}  // namespace kp
