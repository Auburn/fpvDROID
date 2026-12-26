// This system's Display (display/display.h): what it draws off screen against compose_reference, over a table of cases;
// that a present touches what it was told has changed and nothing else; and on Windows the same through a real swap
// chain, whose other buffers are DXGI's to keep up to date, on a window that lies beside the desktop, out of sight.
//
//   desk_display_tests         the tests
//   desk_display_tests time    how long a present takes off screen on each GPU, 2560 x 1440: the whole window and bands
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>

#include "display/display.h"
#include "display/refresh_times.h"
#include "log.h"

#ifdef _WIN32
#include <windows.h>

#include <atomic>
#include <future>
#endif

using namespace kp;
using namespace kp::desk;

namespace {

int failures = 0;

#define CHECK(ok, ...)                              \
  do {                                              \
    if (!(ok)) {                                    \
      std::printf("FAILED (line %d): ", __LINE__);  \
      std::printf(__VA_ARGS__);                     \
      std::printf("\n");                            \
      failures++;                                   \
    }                                               \
  } while (0)

// How far a pixel may be off, in levels of 255. A GPU places a linear fetch between two texels to 8 bits (Direct3D asks
// for no more), so it may be off by 1/512 of the way: half a level a direction between a black texel and a white one,
// which the images here have everywhere; the cubic filter adds up five such fetches with weights that come to a little
// over 1; and the sum is rounded to a level. compose_reference works to the full.
constexpr int kOff = 2;

struct Image {
  int width = 0, height = 0;
  std::vector<uint8_t> px;
  Pixels ref() const { return {px.empty() ? nullptr : px.data(), width, height}; }
  uint8_t *line(int y) { return px.data() + size_t(y) * width * 4; }
};

std::mt19937 rng(7);
int upto(int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); }

// Lines [y0, y1): the hardest there is for a filter to agree on, each texel black, white or any colour; or smooth.
void paint(Image &m, int y0, int y1, bool noise) {
  const int seed = upto(200);
  for (int y = y0; y < y1; y++)
    for (int x = 0; x < m.width; x++) {
      uint8_t *p = m.line(y) + x * 4;
      for (int c = 0; c < 3; c++)
        p[c] = noise ? static_cast<uint8_t>(upto(3) ? upto(2) * 255 : upto(256))
                     : static_cast<uint8_t>(127 + 120 * std::sin(x * 0.05 * (c + 1) + y * 0.031 + seed));
      p[3] = 255;
    }
}

Image image(int w, int h, bool noise) {
  Image m{w, h, std::vector<uint8_t>(size_t(w) * h * 4)};
  paint(m, 0, h, noise);
  return m;
}

// Something that lies over: alpha 0, 255 or (the menu's) between, the colour multiplied by it.
void paint_over(Image &m, const RectI &r, bool between) {
  for (int y = r.y0; y < r.y1; y++)
    for (int x = r.x0; x < r.x1; x++) {
      uint8_t *p = m.line(y) + x * 4;
      const int a = between ? upto(4) * 85 : upto(2) * 255;
      for (int c = 0; c < 3; c++) p[c] = static_cast<uint8_t>(upto(256) * a / 255);
      p[3] = static_cast<uint8_t>(a);
    }
}

Image over(int w, int h, bool between) {
  Image m{w, h, std::vector<uint8_t>(size_t(w) * h * 4)};
  paint_over(m, {0, 0, w, h}, between);
  return m;
}

std::shared_ptr<PictureLayer> as_layer(const Image &m) {
  auto l = std::make_shared<PictureLayer>(m.width, m.height);
  l->draw(0, m.height, [&](uint8_t *px, int, int) { std::memcpy(px, m.px.data(), m.px.size()); });
  return l;
}

struct Worst {
  int off = 0, x = 0, y = 0;
};
Worst compare(const std::vector<uint8_t> &a, const std::vector<uint8_t> &b, int width) {
  Worst w;
  for (size_t i = 0; i < std::min(a.size(), b.size()); i++) {
    if (i % 4 == 3) continue;
    const int off = std::abs(int(a[i]) - int(b[i]));
    if (off > w.off) w = {off, static_cast<int>(i / 4 % size_t(width)), static_cast<int>(i / 4 / size_t(width))};
  }
  return w;
}

std::unique_ptr<Display> off_screen(int w, int h, intptr_t gpu, std::string &why) {
  NativeWindow n;
  n.kind = NativeWindow::Kind::Offscreen;
  n.window = reinterpret_cast<void *>(gpu);
  return make_display(n, w, h, false, why);
}

// ---- the table ----
struct Size {
  int w = 0, h = 0;  // 0: none of it
};
struct Case {
  const char *what;
  Composition c;  // (its card and clip: unless said, none, and the whole window)
  Size picture, layer, card;
  bool noise = true;
  int off = kOff;  // how far a pixel may be off (more where the picture's adjustments magnify a fetch's error)
};

std::vector<Case> cases() {
  std::vector<Case> all;
  const auto add = [&](const char *what, Size window, Rect picture, Size texels) -> Case & {
    all.push_back({what, {window.w, window.h, picture}, texels, {}, {}});
    all.back().c.clip = {0, 0, float(window.w), float(window.h)};
    all.back().c.gain = 1;
    return all.back();
  };
  add("nothing at all", {64, 48}, {}, {}).c.gain = 0;
  add("pixel on pixel", {320, 200}, {0, 0, 320, 200}, {320, 200});
  add("enlarged", {480, 360}, {0, 0, 480, 360}, {180, 121});
  add("enlarged, a smooth picture", {480, 360}, {0, 0, 480, 360}, {180, 121}).noise = false;
  add("enlarged a little, at a broken place", {333, 251}, {10.3f, 7.8f, 301.4f, 226.05f}, {240, 162});
  add("narrower but taller", {300, 200}, {33.5f, 0, 233, 175}, {240, 162});
  add("shrunk", {300, 200}, {20, 13, 200, 150}, {320, 240});
  add("shrunk to a third", {200, 150}, {0, 0, 107, 80}, {320, 240});
  add("cut by the stage", {401, 303}, {-60.5f, -20.25f, 520, 343.5f}, {180, 121}).c.clip = {90, 10, 288.5f, 270.5f};
  add("reaching far outside", {200, 150}, {-900, -700, 2000, 1500}, {160, 120});
  add("a picture of 1 x 1", {64, 48}, {4, 4, 50, 40}, {1, 1});
  add("a window of 1 x 1", {1, 1}, {0, 0, 1, 1}, {16, 16});
  add("a window of 7 x 1, with the menu", {7, 1}, {0, 0, 7, 1}, {3, 5}).c.ui = true;
  add("dimmed", {320, 240}, {0, 0, 320, 240}, {160, 120}).c.bright = 0.45f;
  add("with a layer", {480, 270}, {0, 0, 480, 270}, {320, 180}).layer = {213, 120};
  {
    Case &k = add("the menu alone", {320, 240}, {}, {});
    k.c.clip = {}, k.c.gain = 0, k.c.ui = true;
  }
  {
    Case &k = add("the menu over a picture with a layer", {480, 270}, {0, 0, 480, 270}, {320, 180});
    k.layer = {160, 90}, k.c.ui = true;
  }
  {
    Case &k = add("the menu beside the picture", {481, 271}, {160.5f, 33.2f, 320.25f, 180.1f}, {128, 72});
    k.c.clip = {160, 0, 321, 271}, k.c.ui = true;
  }
  {
    Case &k = add("the card alone", {320, 240}, {0, 0, 320, 240}, {160, 120});
    k.c.card = {0, 0, 320, 240}, k.card = {200, 150}, k.c.gain = 0;
  }
  {
    Case &k = add("the card where no picture ever came", {320, 240}, {0, 0, 320, 240}, {});
    k.c.card = {0, 30, 320, 180}, k.card = {400, 225};
  }
  {
    Case &k = add("half faded", {320, 240}, {0, 0, 320, 240}, {160, 120});
    k.c.card = {0, 0, 320, 240}, k.card = {200, 150}, k.c.gain = 0.5f;
  }
  {
    Case &k = add("a third faded, dimmed, the card of another shape", {320, 240}, {40, 0, 240, 240}, {160, 160});
    k.c.card = {0, 30, 320, 180}, k.card = {160, 90}, k.c.gain = 0.31f, k.c.bright = 0.45f;
  }
  {
    Case &k = add("with a layer, shrunk, dimmed, half faded", {300, 200}, {10, 10, 160, 90}, {320, 180});
    k.layer = {320, 180}, k.c.card = {0, 0, 300, 200}, k.card = {150, 100}, k.c.gain = 0.5f, k.c.bright = 0.6f;
  }
  // The picture's adjustments (picture_adjust.h). A fetch's error is magnified by the matrix (contrast 2^0.3 here, and
  // saturation 1.4 on the colour: a level becomes about two) and by sharpening (1 + amount, and as much again from the
  // four beside), so these may be further off.
  {
    Case &k = add("adjusted: brightness, contrast, saturation, hue", {320, 200}, {0, 0, 320, 200}, {320, 200});
    k.c.adjust = {.brightness = 0.2f, .contrast = 0.3f, .saturation = 0.4f, .hue = -0.25f};
  }
  {  // gamma that darkens, a power of 1.5 at most as steep (one that lightens is as steep as it likes near black, where
     // any error at all comes out many levels: picture_adjust_tests has that one, on numbers)
    Case &k = add("adjusted, enlarged, gamma", {480, 360}, {0, 0, 480, 360}, {180, 121});
    k.c.adjust = {.contrast = 0.3f, .saturation = 0.4f, .gamma = -0.6f}, k.off = 2 * kOff;
  }
  {
    Case &k = add("sharpened, enlarged, a smooth picture", {480, 360}, {0, 0, 480, 360}, {180, 121});
    k.noise = false, k.c.adjust = {.sharpness = 0.8f}, k.off = 3 * kOff;
  }
  {
    Case &k = add("sharpened, shrunk", {300, 200}, {20, 13, 200, 150}, {320, 240});
    k.c.adjust = {.sharpness = 0.5f}, k.off = 3 * kOff;
  }
  {  // what lies over the picture, the card, and the menu as they are
    Case &k = add("adjusted under a layer and the menu, half faded", {480, 270}, {0, 0, 480, 270}, {320, 180});
    k.layer = {320, 180}, k.c.card = {0, 0, 480, 270}, k.card = {200, 150}, k.c.gain = 0.5f, k.c.ui = true;
    k.c.adjust = {.brightness = -0.5f, .saturation = -1};
  }
  return all;
}

void table(intptr_t gpu, const char *on) {
  int worst = 0;
  std::string why;
  std::unique_ptr<Display> d;  // one for all of them (a device takes a third of a second) ...
  for (const Case &k : cases()) {
    const bool anew = !d || (!k.picture.w && k.c.gain > 0);  // ... but where no picture ever came
    if (anew) d = off_screen(k.c.width, k.c.height, gpu, why);
    CHECK(d, "%s, %s: no display: %s", on, k.what, why.c_str());
    if (!d) return;
    CHECK(d->resize(k.c.width, k.c.height), "%s, %s: resize", on, k.what);
    Image picture, layer, card, ui;
    if (k.picture.w) {
      picture = image(k.picture.w, k.picture.h, k.noise);
      d->picture(picture.px.data(), k.picture.w, k.picture.h, 0, k.picture.h);
    }
    if (k.layer.w) layer = over(k.layer.w, k.layer.h, false);
    d->layer(k.layer.w ? as_layer(layer) : nullptr);
    if (k.card.w) {
      card = image(k.card.w, k.card.h, k.noise);
      d->card(card.px.data(), k.card.w, k.card.h);
    }
    if (k.c.ui) {
      ui = over(k.c.width, k.c.height, true);
      d->ui(ui.px.data(), ui.width, ui.height, size_t(ui.width) * 4, nullptr, -1);
    }
    const auto p = d->present(k.c, nullptr, -1);
    CHECK(p.result == Display::Presented::Result::Ok, "%s, %s: not presented", on, k.what);
    std::vector<uint8_t> got, want;
    int w = 0, h = 0;
    CHECK(d->read_back(got, w, h) && w == k.c.width && h == k.c.height, "%s, %s: read back %d x %d", on, k.what, w, h);
    compose_reference(k.c, picture.ref(), layer.ref(), card.ref(), ui.ref(), want);
    CHECK(got.size() == want.size(), "%s, %s: %zu bytes, not %zu", on, k.what, got.size(), want.size());
    const Worst o = compare(got, want, std::max(w, 1));
    worst = std::max(worst, o.off);
    CHECK(o.off <= k.off, "%s, %s: %d levels off at %d, %d", on, k.what, o.off, o.x, o.y);
  }
  std::printf("%s: at most %d of 255 levels off the reference\n", on, worst);
}

// ---- parts ----
// A scene that changes a part at a time, as the screen's does: strips of the picture, places in the menu. What it says
// has changed is right: the lines a filter reaches included.
struct Changing {
  Composition c;
  Image picture, layer, ui;
  std::shared_ptr<PictureLayer> osd;

  Changing(int w, int h) {
    c = {w, h, {60.f, 9.5f, w - 60.f, (w - 60.f) * 0.7f}, {}, {60, 0, w - 60.f, float(h)}, 1, 1, true};
    picture = image(110, 77, true);
    layer = over(110, 77, false);
    osd = as_layer(layer);
    ui = over(w, h, true);
  }
  void give_all(Display &d) {
    d.picture(picture.px.data(), picture.width, picture.height, 0, picture.height);
    d.layer(osd);
    d.ui(ui.px.data(), ui.width, ui.height, size_t(ui.width) * 4, nullptr, -1);
  }
  // Another size of window: the menu's image is made anew, the picture is not
  void size(int w, int h) {
    c.width = w, c.height = h;
    c.clip = {60, 0, w - 60.f, float(h)};
    ui = over(w, h, true);
  }
  // New lines, new places in the menu; what of the window that changes
  std::vector<RectI> step(Display &d) {
    std::vector<RectI> changed;
    if (upto(4)) {
      const int y0 = upto(picture.height), y1 = std::min(y0 + 1 + upto(8), picture.height);
      paint(picture, y0, y1, true);
      d.picture(picture.px.data(), picture.width, picture.height, y0, y1);
      if (!upto(3)) {  // the OSD's lines over it
        paint_over(layer, {0, y0, layer.width, y1}, false);
        osd->draw(y0, y1, [&](uint8_t *px, int lo, int hi) {
          const size_t line = size_t(layer.width) * 4;
          std::memcpy(px + lo * line, layer.line(lo), (hi - lo) * line);
        });
      }
      const float line = c.picture.h / picture.height;
      changed.push_back({int(c.clip.x), int(std::floor(c.picture.y + (y0 - 2) * line)), c.width,
                         int(std::ceil(c.picture.y + (y1 + 2) * line))});
    }
    std::vector<RectI> places;
    for (int k = upto(4); k > 0; k--) {
      const int x = upto(c.width), y = upto(c.height);
      places.push_back(RectI{x, y, x + 1 + upto(40), y + 1 + upto(20)}.cut({0, 0, c.width, c.height}));
      paint_over(ui, places.back(), true);
    }
    d.ui(ui.px.data(), ui.width, ui.height, size_t(ui.width) * 4, places.data(), int(places.size()));
    changed.insert(changed.end(), places.begin(), places.end());
    return changed;
  }
  std::vector<uint8_t> want() const {
    std::vector<uint8_t> px;
    compose_reference(c, picture.ref(), layer.ref(), {}, ui.ref(), px);
    return px;
  }
};

bool shows(Display &d, const std::vector<uint8_t> &want, const Composition &c, const char *when) {
  std::vector<uint8_t> got;
  int w = 0, h = 0;
  if (!d.read_back(got, w, h) || w != c.width || h != c.height) {
    CHECK(false, "%s: read back %d x %d, not %d x %d", when, w, h, c.width, c.height);
    return false;
  }
  const Worst o = compare(got, want, w);
  CHECK(o.off <= kOff, "%s: %d levels off at %d, %d", when, o.off, o.x, o.y);
  return o.off <= kOff;
}

// Is the window what `px` has, in all of r?
bool has(Display &d, const std::vector<uint8_t> &px, const RectI &r) {
  std::vector<uint8_t> got;
  int w = 0, h = 0;
  if (!d.read_back(got, w, h) || got.size() != px.size()) return false;
  for (int y = r.y0; y < r.y1; y++)
    for (size_t i = (size_t(y) * w + r.x0) * 4; i < (size_t(y) * w + r.x1) * 4; i++)
      if (i % 4 != 3 && std::abs(int(got[i]) - int(px[i])) > kOff) return false;
  return true;
}
// r of `from` into `to`, two windows of c's size
void copy(std::vector<uint8_t> &to, const std::vector<uint8_t> &from, const RectI &part, const Composition &c) {
  const RectI r = part.cut({0, 0, c.width, c.height});
  for (int y = r.y0; !r.empty() && y < r.y1; y++) {
    const size_t at = (size_t(y) * c.width + r.x0) * 4;
    std::memcpy(&to[at], &from[at], size_t(r.width()) * 4);
  }
}

void parts(intptr_t gpu) {
  std::string why;
  auto d = off_screen(331, 217, gpu, why);
  CHECK(d, "parts: no display: %s", why.c_str());
  if (!d) return;
  Changing s(331, 217);
  s.give_all(*d);
  d->present(s.c, nullptr, -1);
  for (int k = 0; k < 200; k++) {
    const auto changed = s.step(*d);
    d->present(s.c, changed.data(), int(changed.size()));
    if (k % 10 == 9 && !shows(*d, s.want(), s.c, "after presents of parts")) return;
  }

  // All of the picture is new, but only a part is said to be: the rest is to stay (Present1 forbids touching it)
  const auto before = s.want();
  paint(s.picture, 0, s.picture.height, true);
  d->picture(s.picture.px.data(), s.picture.width, s.picture.height, 0, s.picture.height);
  const auto after = s.want();
  const RectI said[] = {{70, 40, 150, 48}, {140, 44, 200, 60}, {300, 200, 900, 900}, {5, 5, 5, 90}};
  d->present(s.c, said, 4);
  std::vector<uint8_t> want = before;
  for (const RectI &r : said) copy(want, after, r, s.c);
  // The first two lie over each other: they may be drawn as the one rectangle that holds both (Metal draws each)
  if (has(*d, after, {75, 50, 135, 58})) copy(want, after, {70, 40, 200, 60}, s.c);
  shows(*d, want, s.c, "only the parts named are drawn");
  d->present(s.c, nullptr, 0);
  shows(*d, want, s.c, "a present of nothing changes nothing");

  // More parts than anyone would name one by one
  std::vector<RectI> many;
  for (int y = 0; y < s.c.height; y += 5)
    for (int x = y % 7; x < s.c.width; x += 24) many.push_back({x, y, x + 9, y + 3});
  std::vector<uint8_t> dotted;
  if (int w, h; d->read_back(dotted, w, h)) CHECK(compare(dotted, after, w).off > kOff, "nothing is left to draw");
  many.push_back({0, s.c.height - 1, s.c.width, s.c.height});
  many.push_back({0, 0, 1, s.c.height});
  many.push_back({0, 0, s.c.width, 1});
  many.push_back({s.c.width - 1, 0, s.c.width, s.c.height});
  d->present(s.c, many.data(), int(many.size()));
  for (const RectI &r : many) copy(want, after, r, s.c);
  shows(*d, has(*d, after, {0, 0, s.c.width, s.c.height}) ? after : want, s.c, "many parts");  // (all of it, or each)

  // Another size: all of it is drawn, whatever is said to have changed
  CHECK(d->resize(240, 180), "resize");
  s.size(240, 180);
  d->ui(s.ui.px.data(), 240, 180, 240 * 4, nullptr, -1);
  d->present(s.c, said, 1);
  shows(*d, s.want(), s.c, "after a resize");
  CHECK(d->resize(0, 0), "resize to nothing");
  CHECK(d->present(s.c, nullptr, -1).result == Display::Presented::Result::Skipped, "a window of no size");
}

// ---- when ----
void refreshes() {
  const auto is = [](double got, double want, const char *what) {
    CHECK(std::abs(got - want) < 1e-6, "%s: %.6f, not %.6f", what, got, want);
  };
  const Refreshes r{100, 0.016};  // refreshes at 100, 100.016 ...
  is(next_present({}, 5, 0, false), 0, "refreshes that are not known: now");
  is(next_present(r, 100.003, 99.999, false), 100.012, "just after a refresh: shortly before the next");
  is(next_present(r, 100.013, 100.012, false), 100.013, "in its last moments: now, also a second one");
  is(next_present(r, 100.013, 100.002, true), 100.028, "Vsync on, the next has its own: the one after");
  is(next_present(r, 100.0161, 100.013, true), 100.028, "Vsync on, the refresh is past: before the next");
  is(next_present(r, 100.013, 99.99, true), 100.013, "Vsync on, nothing yet for the next: now");
  is(next_present(r, 99.001, 0, true), 99.004, "refreshes before the one that is known");
  is(next_present({100, 0.004}, 100.001, 0, false), 100.002, "240 Hz: half of the time at most");
  double t = 100;  // whatever is asked, whenever: never in the past, never further than a refresh and a half
  for (int k = 0; k < 1000; k++, t += 0.0007) {
    const double at = next_present(r, t, t - 0.001 * (k % 30), k % 2);
    CHECK(at >= t && at < t + 0.0321, "asked at %.4f: %.4f", t, at);
  }
  is(scan_at(r, 100.004, 0.5), 100.008, "the scan comes to the middle");
  is(scan_at(r, 100.009, 0.5), 100.024, "... which it has just passed: the next one");
  is(scan_at(r, 100.009, 1), 100.016, "... to the bottom");
  is(scan_at(r, 100.009, 0), 100.016, "... to the top");
}

#ifdef _WIN32
// ---- through a real swap chain ----
// A window beside the desktop: it counts as visible, and nothing of it is on any screen.
HWND window_out_of_sight(int w, int h) {
  static const wchar_t *name = [] {
    WNDCLASSW c{};
    c.lpfnWndProc = DefWindowProcW;
    c.hInstance = GetModuleHandleW(nullptr);
    c.lpszClassName = L"fpvdroid_display_tests";
    RegisterClassW(&c);
    return c.lpszClassName;
  }();
  const int x = GetSystemMetrics(SM_XVIRTUALSCREEN) + GetSystemMetrics(SM_CXVIRTUALSCREEN) + 2000;
  HWND window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, name, L"", WS_POPUP, x, 0, w, h, nullptr, nullptr,
                                GetModuleHandleW(nullptr), nullptr);
  if (window) ShowWindow(window, SW_SHOWNOACTIVATE);
  return window;
}

void pump() {
  MSG m;
  while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
}

using Result = Display::Presented::Result;

// Presents once there is room for it; false: not shown within a second.
bool show(Display &d, const Composition &c, const RectI *changed, int n) {
  for (int k = 0; k < 10; k++) {
    if (!d.wait_room(100)) continue;
    const auto p = d.present(c, changed, n);
    if (p.result == Result::Ok) return true;
    if (p.result == Result::Lost) return false;
    n = -1;
  }
  return false;
}

// Every present names its parts, and every one of the chain's buffers has to come out whole
void chain(HWND window, bool vsync) {
  const char *mode = vsync ? "swap chain, Vsync on" : "swap chain, Vsync off";
  std::string why;
  NativeWindow n;
  n.kind = NativeWindow::Kind::Win32;
  n.window = window;
  Changing s(171, 117);
  SetWindowPos(window, nullptr, 0, 0, 171, 117, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
  auto d = make_display(n, 171, 117, vsync, why);
  CHECK(d, "%s: no display: %s", mode, why.c_str());
  if (!d) return;
  CHECK(d->refresh_hz() >= 0, "%s: refresh", mode);
  s.give_all(*d);
  CHECK(show(*d, s.c, nullptr, -1), "%s: the first present", mode);
  shows(*d, s.want(), s.c, mode);
  int shown = 0;
  for (int k = 0; k < 150; k++) {
    pump();
    if (k == 70) {
      SetWindowPos(window, nullptr, 0, 0, 222, 140, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
      CHECK(d->resize(222, 140), "%s: resize", mode);
      s.size(222, 140);
      d->ui(s.ui.px.data(), 222, 140, 222 * 4, nullptr, -1);
    }
    if (k == 100) d->set_vsync(!vsync);
    const auto changed = s.step(*d);
    if (!show(*d, s.c, changed.data(), int(changed.size()))) {
      CHECK(false, "%s: present %d was not taken", mode, k);
      return;
    }
    shown++;
    if (!shows(*d, s.want(), s.c, mode)) {
      std::printf("  (present %d)\n", k);
      return;
    }
  }
  std::printf("%s: %d presents of parts, each whole in the buffer shown; %.2f Hz\n", mode, shown, d->refresh_hz());

  ShowWindow(window, SW_HIDE);
  d->wait_room(20);
  CHECK(d->present(s.c, nullptr, 0).result == Result::Skipped, "%s: a hidden window", mode);
  ShowWindow(window, SW_SHOWNOACTIVATE);
  s.step(*d);
  CHECK(show(*d, s.c, nullptr, 0), "%s: shown again", mode);
  shows(*d, s.want(), s.c, "all of it is drawn after a present that was skipped");

  DestroyWindow(window);
  bool lost = false;
  for (int k = 0; k < 20 && !lost; k++) d->wait_room(20), lost = d->present(s.c, nullptr, -1).result == Result::Lost;
  // (a destroyed window is not a visible one either: skipped or lost, but nothing worse)
  d.reset();
}

// The window's thread stands still (the user holds its title bar) while the render thread makes a Display, presents,
// resizes and lets go of it; and a new Display on the same window straight after. Nothing of that may wait for a
// message to be answered.
void still_window(HWND window) {
  std::atomic<int> steps{0};  // each a call that came back
  auto done = std::async(std::launch::async, [window, &steps] {
    for (int k = 0; k < 4; k++) {
      std::string why;
      NativeWindow n;
      n.kind = NativeWindow::Kind::Win32;
      n.window = window;
      auto d = make_display(n, 200 + k, 150, false, why);
      steps++;
      if (!d) return "Display " + std::to_string(k) + " on the same window: " + why;
      Composition c{200 + k, 150, {}, {}, {}, 0, 1, false};
      if (!show(*d, c, nullptr, -1)) return std::string("no present");
      steps++;
      if (!d->resize(300, 160 + k)) return std::string("no resize");
      steps++;
      c.width = 300, c.height = 160 + k;
      if (!show(*d, c, nullptr, -1)) return std::string("no present after the resize");
      steps++;
      d.reset();
      steps++;
    }
    return std::string();
  });
  // (by steps, not in all: on a PC with its hands full the whole of it has taken more than ten seconds)
  for (int before = -1; done.wait_for(std::chrono::seconds(20)) != std::future_status::ready;) {
    if (const int now = steps; now != before) {
      before = now;
      continue;
    }
    std::printf("FAILED: the render thread waits for the window's, after %d calls (by turns make, present, resize, "
                "present, let go)\n", before);
    std::_Exit(1);  // it can never be joined
  }
  const std::string why = done.get();
  CHECK(why.empty(), "with the window's thread standing still: %s", why.c_str());
}
#endif

// ---- how long ----
double ms_since(std::chrono::steady_clock::time_point t) {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
}

// 1280 x 720 enlarged over a 2560 x 1440 window beside a menu 440 pixels wide, HDZero's OSD over it: from the new
// lines' upload until the GPU has drawn them, one present at a time, and what of that is the CPU's part.
void times() {
  constexpr int w = 2560, h = 1440, menu = 440;
#ifdef _WIN32
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);  // the app's render thread is put first too
#endif
  for (intptr_t gpu = 1;; gpu++) {
    std::string why;
    auto d = off_screen(w, h, gpu, why);
    if (!d) break;
    Image picture = image(1280, 720, false), layer = over(1280, 720, false);
    Image ui{w, h, std::vector<uint8_t>(size_t(w) * h * 4)};
    paint_over(ui, {0, 0, menu, h}, true);
    d->picture(picture.px.data(), 1280, 720, 0, 720);
    d->layer(as_layer(layer));
    d->ui(ui.px.data(), w, h, size_t(w) * 4, nullptr, -1);
    const Rect at = layout({menu, 0, w - menu, h}, 16.f / 9, Fit::Fit, 1);
    const Composition c{w, h, at, {}, {menu, 0, w - menu, h}, 1, 1, true};
    const Composition full{w, h, {0, 0, w, h}, {}, {0, 0, w, h}, 1, 1, false};
    d->present(c, nullptr, -1);
    struct Kind {
      const char *what;
      const Composition &c;
      int lines, taken;  // of the window; the picture's that are new in them
    } kinds[] = {{"menu beside: a whole new picture", c, h, 720}, {"menu beside: the whole window", c, h, 0},
                 {"menu beside: a 32-line band", c, 32, 16},      {"menu beside: an 8-line band", c, 8, 4},
                 {"full screen: a whole new picture", full, h, 720}, {"full screen: the whole window", full, h, 0},
                 {"full screen: a 32-line band", full, 32, 16},   {"full screen: an 8-line band", full, 8, 4}};
    for (const Kind &k : kinds) {
      std::vector<double> all, cpu;
      const auto begun = std::chrono::steady_clock::now();
      for (int i = 0; ms_since(begun) < 1200; i++) {
        const int slots = h / k.lines, y = (i % slots) * k.lines, line = (i * k.taken) % (720 - k.taken + 1);
        const RectI band{&k.c == &full ? 0 : menu, y, w, y + k.lines};
        const auto t0 = std::chrono::steady_clock::now();
        if (k.taken) d->picture(picture.px.data(), 1280, 720, line, line + k.taken);
        d->present(k.c, k.lines == h ? nullptr : &band, k.lines == h ? -1 : 1);
        cpu.push_back(ms_since(t0));
        d->wait_room(1000);
        all.push_back(ms_since(t0));
      }
      const auto q = [](std::vector<double> &v, double p) {
        std::sort(v.begin(), v.end());
        return v[std::min(v.size() - 1, static_cast<size_t>(p * double(v.size())))];
      };
      std::printf("  %-32s %.3f ms (one in twenty over %.3f), of it %.3f until the call returns; %zu presents\n",
                  k.what, q(all, 0.5), q(all, 0.95), q(cpu, 0.5), all.size());
    }
  }
}

}  // namespace

int main(int argc, char **argv) {
  if (argc > 1 && !std::strcmp(argv[1], "time")) {
    set_log_debug(true);  // which GPU it is
    set_log_sink([](LogLevel, const char *line) { std::printf("%s\n", line); });
    return times(), 0;
  }
  std::setvbuf(stdout, nullptr, _IONBF, 0);  // what was found so far is there to read even if a driver ends all this
  std::string why;
  if (!off_screen(64, 64, 0, why)) {
    std::printf("nothing to draw with here: %s\n", why.c_str());
    return 77;
  }
  refreshes();
  table(0, "this system's GPU");
  parts(0);
#ifdef _WIN32
  table(-1, "Windows' own renderer");
  parts(-1);
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  if (HWND window = window_out_of_sight(300, 200)) {
    still_window(window);
    pump();
    chain(window, false);
    chain(window_out_of_sight(171, 117), true);
  } else {
    std::printf("no window to be had here: the swap chain is not tested\n");
  }
#endif
  std::printf(failures ? "%d failed\n" : "all well\n", failures);
  return failures ? 1 : 0;
}
