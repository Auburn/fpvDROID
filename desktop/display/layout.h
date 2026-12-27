// fpvDROID desktop: where the picture goes, by the rule of the Android app's renderer (native/render/picture_layout.h).
#pragma once
#include <algorithm>
#include <vector>

#include "picture_layout.h"

namespace kp::desk {

using kp::Fit;
using kp::layout;
using kp::Rect;

// A Rect in whole pixels: [x0, x1) x [y0, y1).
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

// The view settings: how the picture is laid out on its part of the window.
struct ViewOpts {
  float aspect = 4.f / 3;
  Fit fit = Fit::Fit;
  float scale = 1;  // against what `fit` gives, about the middle
  bool operator==(const ViewOpts &) const = default;
};

}  // namespace kp::desk
