// Where the picture goes (native/render/picture_layout.h), against places worked out by hand.
#include <cmath>
#include <cstdio>

#include "checks.h"
#include "display/layout.h"

using namespace kp::desk;

static bool near(const Rect &a, const Rect &b) {
  const auto n = [](float p, float q) { return std::fabs(p - q) < 0.01f; };
  return n(a.x, b.x) && n(a.y, b.y) && n(a.w, b.w) && n(a.h, b.h);
}

static void by_hand() {
  constexpr float k43 = 4.f / 3, k169 = 16.f / 9;
  struct Case {
    const char *what;
    Rect win;
    float aspect;
    Fit fit;
    float scale;
    Rect want;
  };
  const Case cases[] = {
      // a window wider than the picture: its height decides
      {"4:3 in 1920 x 1080", {0, 0, 1920, 1080}, k43, Fit::Fit, 1, {240, 0, 1440, 1080}},
      {"4:3 cropped into 1920 x 1080", {0, 0, 1920, 1080}, k43, Fit::Crop, 1, {0, -180, 1920, 1440}},
      {"4:3 stretched to 1920 x 1080", {0, 0, 1920, 1080}, k43, Fit::Stretch, 1, {0, 0, 1920, 1080}},
      // a taller one: its width does
      {"16:9 in 900 x 1600", {0, 0, 900, 1600}, k169, Fit::Fit, 1, {0, 546.875f, 900, 506.25f}},
      {"16:9 cropped into 900 x 1600", {0, 0, 900, 1600}, k169, Fit::Crop, 1, {-972.222f, 0, 2844.444f, 1600}},
      {"16:9 stretched to 900 x 1600", {0, 0, 900, 1600}, k169, Fit::Stretch, 1, {0, 0, 900, 1600}},
      // of the picture's own shape: all three are the window
      {"16:9 in 1280 x 720", {0, 0, 1280, 720}, 1280.f / 720, Fit::Fit, 1, {0, 0, 1280, 720}},
      {"16:9 cropped into 1280 x 720", {0, 0, 1280, 720}, 1280.f / 720, Fit::Crop, 1, {0, 0, 1280, 720}},
      // beside the menu: 400 pixels of a 1920 x 1080 window are the menu's
      {"4:3 beside the menu", {400, 0, 1520, 1080}, k43, Fit::Fit, 1, {440, 0, 1440, 1080}},
      {"16:9 beside the menu", {400, 0, 1520, 1080}, k169, Fit::Fit, 1, {400, 112.5f, 1520, 855}},
      // a size of its own, about the middle
      {"4:3 at 50 %", {0, 0, 1920, 1080}, k43, Fit::Fit, 0.5f, {600, 270, 720, 540}},
      {"4:3 at 150 %", {0, 0, 1920, 1080}, k43, Fit::Fit, 1.5f, {-120, -270, 2160, 1620}},
      {"4:3 cropped at 50 %", {0, 0, 1920, 1080}, k43, Fit::Crop, 0.5f, {480, 180, 960, 720}},
      {"stretched at 80 %", {0, 0, 1000, 500}, k43, Fit::Stretch, 0.8f, {100, 50, 800, 400}},
      {"at 80 % beside the menu", {400, 100, 1000, 500}, 2, Fit::Fit, 0.8f, {500, 150, 800, 400}},
      // no shape known, no window: nothing to divide by
      {"no aspect", {0, 0, 640, 480}, 0, Fit::Fit, 1, {0, 0, 640, 480}},
      {"no height", {0, 0, 640, 0}, k43, Fit::Fit, 1, {0, 0, 640, 0}},
  };
  for (const Case &c : cases) {
    g_checks++;
    const Rect r = layout(c.win, c.aspect, c.fit, c.scale);
    if (near(r, c.want)) continue;
    g_failed++;
    std::fprintf(stderr, "%s: %.3f %.3f %.3f x %.3f, not %.3f %.3f %.3f x %.3f\n", c.what, r.x, r.y, r.w, r.h, c.want.x,
                 c.want.y, c.want.w, c.want.h);
  }
}

int main() {
  by_hand();
  return done("layout_tests");
}
