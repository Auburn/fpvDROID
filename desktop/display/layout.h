// fpvDROID desktop: where the picture goes. Rect, Fit, ViewOpts and layout() are native/render's (video_renderer.h), said
// here again because that header brings OpenGL ES with it; tests/layout_tests.cpp holds the two against each other's rule.
#pragma once
#include <algorithm>
#include <vector>

namespace kp::desk {

// A rectangle in pixels from the window's top left.
struct Rect {
  float x = 0, y = 0, w = 0, h = 0;
  bool operator==(const Rect &) const = default;
};

// ... in whole pixels: [x0, x1) x [y0, y1).
struct RectI {
  int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  bool empty() const { return x0 >= x1 || y0 >= y1; }
  int width() const { return x1 - x0; }
  int height() const { return y1 - y0; }
  RectI cut(const RectI &o) const { return {std::max(x0, o.x0), std::max(y0, o.y0), std::min(x1, o.x1), std::min(y1, o.y1)}; }
  RectI with(const RectI &o) const {  // the smallest that holds both
    if (empty()) return o;
    if (o.empty()) return *this;
    return {std::min(x0, o.x0), std::min(y0, o.y0), std::max(x1, o.x1), std::max(y1, o.y1)};
  }
  bool operator==(const RectI &) const = default;
};

enum class Fit {
  Fit = 0,      // the whole picture, as large as fits its window (black bars where the shapes differ)
  Stretch = 1,  // the picture pulled to the window's shape
  Crop = 2,     // the window filled, the picture's overflow cut off
};

// The view settings: how the picture is laid out on its part of the window.
struct ViewOpts {
  float aspect = 4.f / 3;
  Fit fit = Fit::Fit;
  float scale = 1;  // against what `fit` gives, about the middle
  bool operator==(const ViewOpts &) const = default;
};

// Where a picture lands in `win` (it may reach outside: Crop, scale > 1).
Rect layout(const Rect &win, float aspect, Fit fit, float scale);

}  // namespace kp::desk
