// Where the picture goes (display/layout.h): against places worked out by hand, and against native/render's own
// layout(), of which it is a copy. That one stands in a file full of OpenGL ES, which not every desktop has the headers
// of, so the two are compared as text: whoever changes the phone's rule finds out here that the desktop has it too.
#include <cctype>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>

#include "display/layout.h"

using namespace kp::desk;

static int g_checks = 0, g_failed = 0;
#define CHECK(c)                                                                  \
  do {                                                                            \
    g_checks++;                                                                   \
    if (!(c)) {                                                                   \
      g_failed++;                                                                 \
      std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c);  \
    }                                                                             \
  } while (0)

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

// The function `Rect layout(...) { ... }` of a source, without its comments and spaces; "": it is not there.
static std::string layout_of(const std::string &path) {
  std::ifstream f(path, std::ios::binary);
  const std::string s{std::istreambuf_iterator<char>(f), {}};
  const size_t from = s.find("\nRect layout("), to = s.find("\n}", from);
  if (from == std::string::npos || to == std::string::npos) return "";
  std::string out;
  for (size_t i = from; i < to; i++) {
    if (s.compare(i, 2, "//") == 0) i = s.find('\n', i);
    if (!std::isspace(static_cast<unsigned char>(s[i]))) out += s[i];
  }
  return out;
}

static void as_on_the_phone() {
  std::string here = __FILE__;  // desktop/tests/layout_tests.cpp
  here.resize(here.find_last_of("/\\"));
  const std::string phone = layout_of(here + "/../../native/render/video_renderer.cpp");
  const std::string desk = layout_of(here + "/../display/layout.cpp");
  CHECK(phone.size() > 100);
  CHECK(phone == desk);
}

int main() {
  by_hand();
  as_on_the_phone();
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
