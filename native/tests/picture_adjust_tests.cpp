// The picture's adjustments (render/picture_adjust.h), on numbers: each setting does what it says and nothing else
// (grey stays grey through hue and saturation, black and white through gamma, the luma through hue), neutral settings
// change nothing, and the CPU's whole-picture pass (the web version's) draws what adjust_pixel() does. The shaders are
// held against adjust_pixel() in video_renderer_tests.cpp and dvr_resample_tests.cpp.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

#include "picture_adjust.h"

namespace {
int failed = 0, checks = 0;
#define CHECK(x) (++checks, (x) ? void() : (++failed, void(std::printf("%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #x))))

using kp::PictureAdjust;
using kp::Rgb;

Rgb px(const PictureAdjust &a, Rgb c, Rgb around = {}) { return kp::adjust_pixel(kp::adjust_terms(a), c, around); }
bool near(const Rgb &a, const Rgb &b, float tol = 1e-4f) {
  for (int i = 0; i < 3; i++)
    if (std::abs(a[i] - b[i]) > tol) return false;
  return true;
}
float luma(const Rgb &c) { return 0.299f * c[0] + 0.587f * c[1] + 0.114f * c[2]; }
float chroma(const Rgb &c) {  // how far from grey
  const float y = luma(c);
  return std::hypot((c[2] - y) / 1.772f, (c[0] - y) / 1.402f);
}

void neutral_changes_nothing() {
  CHECK(!kp::adjust_terms({}).on);
  const Rgb c{0.2f, 0.7f, 0.4f};
  CHECK(px({}, c) == c);
  std::vector<uint8_t> pic = {1, 2, 3, 255, 200, 100, 50, 255}, was = pic, scratch;
  kp::adjust_picture(kp::adjust_terms({}), pic.data(), 2, 1, scratch);
  CHECK(pic == was);
}

void out_of_range_is_held_in() {
  const float nan = std::numeric_limits<float>::quiet_NaN();
  const PictureAdjust a = PictureAdjust{.brightness = 7, .contrast = -9, .saturation = nan, .hue = 2, .gamma = -3,
                                        .sharpness = -1}
                              .clamped();
  CHECK(a == (PictureAdjust{.brightness = 1, .contrast = -1, .saturation = 0, .hue = 1, .gamma = -1, .sharpness = 0}));
}

void brightness_adds_its_span() {
  const Rgb grey{0.5f, 0.5f, 0.5f};
  CHECK(near(px({.brightness = 1}, grey), {0.75f, 0.75f, 0.75f}));
  CHECK(near(px({.brightness = -1}, grey), {0.25f, 0.25f, 0.25f}));
  CHECK(near(px({.brightness = 1}, {0.9f, 0.9f, 0.9f}), {1, 1, 1}));  // clipped, not wrapped
}

void contrast_spreads_about_mid_grey() {
  CHECK(near(px({.contrast = 1}, {0.5f, 0.5f, 0.5f}), {0.5f, 0.5f, 0.5f}));
  CHECK(near(px({.contrast = 1}, {0.6f, 0.4f, 0.5f}), {0.7f, 0.3f, 0.5f}));    // twice as far from 0.5
  CHECK(near(px({.contrast = -1}, {0.7f, 0.3f, 0.5f}), {0.6f, 0.4f, 0.5f}));   // half as far
}

void saturation_and_hue_keep_grey_and_luma() {
  const Rgb grey{0.3f, 0.3f, 0.3f}, c{0.8f, 0.3f, 0.2f};
  for (const float v : {-1.f, -0.4f, 0.5f, 1.f}) {
    CHECK(near(px({.saturation = v}, grey), grey));
    CHECK(near(px({.hue = v}, grey), grey));
    const Rgb soft{0.55f, 0.45f, 0.4f};  // (a strong colour turned far may leave 0..1, and be clipped)
    CHECK(std::abs(luma(px({.hue = v}, soft)) - luma(soft)) < 1e-4f);
  }
  const Rgb none = px({.saturation = -1}, c);
  CHECK(near(none, {luma(c), luma(c), luma(c)}));
  const Rgb more = px({.saturation = 0.5f}, {0.5f, 0.4f, 0.45f});
  CHECK(std::abs(chroma(more) - 1.5f * chroma({0.5f, 0.4f, 0.45f})) < 1e-4f);
  // hue at +1 and -1 turn the colour by the same amount, apart; neither leaves it where it was
  const Rgb soft{0.55f, 0.45f, 0.4f}, up = px({.hue = 1}, soft), down = px({.hue = -1}, soft);
  CHECK(!near(up, soft, 0.01f) && !near(down, soft, 0.01f) && !near(up, down, 0.01f));
  CHECK(std::abs(chroma(up) - chroma(soft)) < 1e-4f && std::abs(chroma(down) - chroma(soft)) < 1e-4f);
}

void gamma_moves_midtones_only() {
  for (const float g : {-1.f, 1.f}) {
    CHECK(near(px({.gamma = g}, {0, 0, 0}), {0, 0, 0}));
    CHECK(near(px({.gamma = g}, {1, 1, 1}), {1, 1, 1}));
  }
  CHECK(near(px({.gamma = 1}, {0.25f, 0.25f, 0.25f}), {0.5f, 0.5f, 0.5f}));        // 0.25 ^ 0.5
  CHECK(near(px({.gamma = -1}, {0.5f, 0.5f, 0.5f}), {0.25f, 0.25f, 0.25f}));       // 0.5 ^ 2
}

void sharpness_lifts_detail_not_flat() {
  const Rgb flat{0.4f, 0.4f, 0.4f};
  CHECK(near(px({.sharpness = 1}, flat, flat), flat));
  const Rgb bright{0.6f, 0.6f, 0.6f};  // a pixel brighter than those beside it
  const Rgb out = px({.sharpness = 1}, bright, flat);
  CHECK(near(out, {0.6f + 1.5f * 0.2f, 0.6f + 1.5f * 0.2f, 0.6f + 1.5f * 0.2f}));
}

// The CPU's pass over a whole picture against adjust_pixel, pixel by pixel, the four beside each read as the
// shaders read them (edges clamped): within a level of 255 (its gamma table).
void the_whole_picture_is_each_pixel() {
  constexpr int w = 23, h = 17;
  std::vector<uint8_t> pic(w * h * 4);
  uint32_t seed = 7;
  for (auto &b : pic) seed = seed * 1664525u + 1013904223u, b = uint8_t(seed >> 24);
  const PictureAdjust sets[] = {
      {.brightness = 0.3f},
      {.contrast = 0.6f, .saturation = -0.3f, .hue = 0.2f},
      {.gamma = 0.7f},
      {.brightness = -0.2f, .contrast = 0.2f, .saturation = 0.8f, .hue = -0.6f, .gamma = -0.4f, .sharpness = 0.7f},
  };
  for (const PictureAdjust &a : sets) {
    const kp::AdjustTerms t = kp::adjust_terms(a);
    std::vector<uint8_t> out = pic, scratch;
    kp::adjust_picture(t, out.data(), w, h, scratch);
    int worst = 0;
    const auto at = [&](int x, int y, int k) {
      return pic[(std::clamp(y, 0, h - 1) * w + std::clamp(x, 0, w - 1)) * 4 + k] / 255.f;
    };
    for (int y = 0; y < h; y++)
      for (int x = 0; x < w; x++) {
        Rgb c, around;
        for (int k = 0; k < 3; k++)
          c[k] = at(x, y, k), around[k] = (at(x - 1, y, k) + at(x + 1, y, k) + at(x, y - 1, k) + at(x, y + 1, k)) / 4;
        const Rgb want = kp::adjust_pixel(t, c, around);
        for (int k = 0; k < 3; k++)
          worst = std::max(worst, std::abs(int(out[(y * w + x) * 4 + k]) - int(std::lround(want[k] * 255))));
        CHECK(out[(y * w + x) * 4 + 3] == pic[(y * w + x) * 4 + 3]);  // the fourth byte as it was
      }
    CHECK(worst <= 1);
  }
}
}  // namespace

int main() {
  neutral_changes_nothing();
  out_of_range_is_held_in();
  brightness_adds_its_span();
  contrast_spreads_about_mid_grey();
  saturation_and_hue_keep_grey_and_luma();
  gamma_moves_midtones_only();
  sharpness_lifts_detail_not_flat();
  the_whole_picture_is_each_pixel();
  std::printf("picture_adjust: %d checks, %d failed\n", checks, failed);
  return failed ? 1 : 0;
}
