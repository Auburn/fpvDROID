// fpvDROID: where a picture lands in its window. Pure arithmetic, with no GL in it: the app's renderer (video_renderer.h) and
// the desktop's displays (desktop/display) lay it out alike.
#pragma once

namespace kp {

enum class Fit {
  Fit = 0,      // the whole picture, as large as fits its window (black bars where the shapes differ)
  Stretch = 1,  // the picture pulled to the window's shape
  Crop = 2,     // the window filled, the picture's overflow cut off
};

// A rectangle in pixels from the viewport's top left.
struct Rect {
  float x = 0, y = 0, w = 0, h = 0;
  bool operator==(const Rect &) const = default;
};

// Where a picture lands in the window `win`, both in pixels from the viewport's top left (it may reach outside
// the window: Crop, scale > 1).
inline Rect layout(const Rect &win, float aspect, Fit fit, float scale) {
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

}  // namespace kp
