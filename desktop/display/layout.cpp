// fpvDROID desktop: where the picture goes. See layout.h.
#include "layout.h"

namespace kp::desk {

Rect layout(const Rect &win, float aspect, Fit fit, float scale) {
  float w = win.w, h = win.h;
  if (fit != Fit::Stretch && win.w > 0 && win.h > 0 && aspect > 0) {
    const bool window_wider = win.w / win.h > aspect;
    // Fit: the window's short side limits the picture; Crop: its long side does
    if ((fit == Fit::Fit) == window_wider) w = win.h * aspect;
    else h = win.w / aspect;
  }
  w *= scale;
  h *= scale;
  return {win.x + (win.w - w) / 2, win.y + (win.h - h) / 2, w, h};
}

}  // namespace kp::desk
