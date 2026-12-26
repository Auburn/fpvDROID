// The render loop (display/screen.h) on a display that is made up here: it notes every call, can stand still, show
// nothing, be lost, and holds what is presented against the rules of display/reference.cpp. A change that the loop does
// not name to the display stays off this one's glass, as it would stay off a real one's.
//   PROGRAM [CASE...]     all cases, or those named
#ifdef _WIN32
#include <windows.h>
#include <mmsystem.h>
#pragma comment(lib, "user32")
#pragma comment(lib, "winmm")
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "display/screen.h"
#include "latency.h"
#include "log.h"

using namespace kp;
using namespace kp::desk;
using Clock = std::chrono::steady_clock;
using Result = Display::Presented::Result;
using Path = Display::Path;

static std::atomic<int> g_checks{0}, g_failed{0};
#define CHECK(c)                                                                  \
  do {                                                                            \
    g_checks++;                                                                   \
    if (!(c)) {                                                                   \
      g_failed++;                                                                 \
      std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c);  \
    }                                                                             \
  } while (0)

static double now_s() { return std::chrono::duration<double>(Clock::now().time_since_epoch()).count(); }
static void nap(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
template <class F>
static bool until(F &&f, int ms = 3000) {
  for (const double end = now_s() + ms * 1e-3; !f();) {
    if (now_s() > end) return f();
    std::this_thread::sleep_for(std::chrono::microseconds(200));
  }
  return true;
}

// ---- the made-up display ----

struct Call {
  enum What { Make, Gone, Resize, Vsync, Room, Due, Picture, Layer, Card, Ui, Present } what;
  double t = 0;          // when it was made (Present: begun)
  int a = 0, b = 0;      // Picture: its lines; Make, Resize, Card: the size; Vsync: on; Room: ms, and if there was any
  std::vector<RectI> r = {};  // Present: the parts that changed (n >= 0); Ui: the same
  int n = 0;
  Composition c = {};
  Result result = Result::Ok;
};

struct Image {
  std::vector<uint8_t> px;
  int w = 0, h = 0;
  Pixels pixels() const { return {px.empty() ? nullptr : px.data(), w, h}; }
};

// What outlives a display: the notes, how it is to behave, and what is on the glass.
struct Glass {
  std::mutex m;
  std::vector<Call> calls;
  std::vector<uint8_t> picture;                    // the display's, as it was presented last
  std::condition_variable cv;
  std::atomic<bool> room{true}, stuck{false};      // wait_room; a present that does not come back until it is let go
  std::atomic<int> no_display{0};                  // so many displays that cannot be made
  std::atomic<Result> result{Result::Ok};
  std::atomic<Path> path{Path::Direct};
  std::atomic<float> hz{240};
  std::atomic<int> present_us{0}, ui_us{0};        // how long those take
  std::atomic<bool> looks{true};                   // hold what is presented against the reference
  std::function<double(double)> due;               // (set before a display is made)
  std::function<void()> in_present;
  std::atomic<bool> busy{false};                   // a present is under way
  std::atomic<int> wrong{0};

  void note(Call c) {
    if (c.t <= 0) c.t = now_s();
    std::lock_guard l(m);
    calls.push_back(std::move(c));
  }
  std::vector<Call> all() {
    std::lock_guard l(m);
    return calls;
  }
  std::vector<Call> all(Call::What w) {
    std::vector<Call> v = all();
    std::erase_if(v, [w](const Call &c) { return c.what != w; });
    return v;
  }
  void forget() {
    std::lock_guard l(m);
    calls.clear();
  }
  int count(Call::What w) { return static_cast<int>(all(w).size()); }
  Call first(Call::What w) {
    const auto v = all(w);
    return v.empty() ? Call{w} : v.front();
  }
  bool shows(const std::vector<uint8_t> &px) {
    std::lock_guard l(m);
    return picture == px;
  }
  Call latest(Call::What w) {
    const auto v = all(w);
    return v.empty() ? Call{w} : v.back();
  }
  Composition last() { return latest(Call::Present).c; }
  // Nothing was asked of the display for this long
  bool quiet(int ms) {
    double seen = now_s();
    size_t n = 0;
    return until([&] {
      std::lock_guard l(m);
      if (busy) seen = now_s();
      if (calls.size() != n) n = calls.size(), seen = now_s();
      return now_s() - seen > ms * 1e-3;
    });
  }
};

class MadeUp : public Display {
public:
  MadeUp(Glass &g, int w, int h) : _g(g), _w(w), _h(h) { _g.note({.what = Call::Make, .a = w, .b = h}); }
  ~MadeUp() override { _g.note({.what = Call::Gone}); }
  const char *name() const override { return "made up"; }
  bool resize(int w, int h) override {
    _g.note({.what = Call::Resize, .a = w, .b = h});
    _w = w, _h = h;
    _shown.clear();
    _not_named.clear();
    return true;
  }
  void set_vsync(bool on) override { _g.note({.what = Call::Vsync, .a = on}); }
  bool wait_room(int ms) override {
    const bool ok = until([&] { return _g.room.load(); }, ms);
    _g.note({.what = Call::Room, .a = ms, .b = ok});
    return ok;
  }
  double due(double now) override {
    _g.note({.what = Call::Due});
    return _g.due ? _g.due(now) : 0;
  }
  void picture(const uint8_t *rgbx, int w, int h, int y0, int y1) override {
    _g.note({.what = Call::Picture, .a = y0, .b = y1});
    if (w != _picture.w || h != _picture.h) CHECK(y0 == 0 && y1 == h);
    _picture.w = w, _picture.h = h;
    _picture.px.resize(size_t(w) * h * 4);
    std::memcpy(&_picture.px[size_t(y0) * w * 4], rgbx + size_t(y0) * w * 4, size_t(y1 - y0) * w * 4);
  }
  void layer(std::shared_ptr<const PictureLayer> l) override {
    _g.note({.what = Call::Layer, .a = l != nullptr});
    if (l != _from) {
      _layer = {};
      if (l) _layer = {std::vector<uint8_t>(size_t(l->width) * l->height * 4), l->width, l->height};
      _seen = 0;
      _from = l;
    }
    if (l)
      l->changes(_seen, [&](int lo, int hi, const uint8_t *px) {
        std::memcpy(&_layer.px[size_t(lo) * l->width * 4], px, size_t(hi - lo) * l->width * 4);
      });
  }
  void card(const uint8_t *rgbx, int w, int h) override {
    _g.note({.what = Call::Card, .a = w, .b = h});
    _card = {std::vector<uint8_t>(rgbx, rgbx + size_t(w) * h * 4), w, h};
  }
  void ui(const uint8_t *rgba, int w, int h, size_t stride, const RectI *changed, int n) override {
    CHECK(w == _w && h == _h && n > 0);
    if (const int us = _g.ui_us; us > 0) std::this_thread::sleep_for(std::chrono::microseconds(us));
    _g.note({.what = Call::Ui, .a = w, .b = h, .r = {changed, changed + n}, .n = n});
    if (w != _ui.w || h != _ui.h) {
      _ui = {std::vector<uint8_t>(size_t(w) * h * 4), w, h};
      copy(rgba, stride, {0, 0, w, h});
    }
    for (int i = 0; i < n; i++) copy(rgba, stride, changed[i]);
  }
  Presented present(const Composition &c, const RectI *changed, int n) override {
    _g.busy = true;
    const double t = now_s();
    CHECK(c.width == _w && c.height == _h);
    CHECK(!c.ui || (_ui.w == _w && _ui.h == _h));
    CHECK(c.gain == 0 || !_picture.px.empty());
    CHECK(c.gain == 1 || !_card.px.empty());
    if (_g.in_present) _g.in_present();
    if (const int us = _g.present_us; us > 0) std::this_thread::sleep_for(std::chrono::microseconds(us));
    {
      std::unique_lock l(_g.m);
      _g.cv.wait(l, [&] { return !_g.stuck; });
    }
    const Result result = _g.result;
    std::vector<RectI> parts;
    if (n > 0) parts.assign(changed, changed + n);
    for (const RectI &r : parts) CHECK(!r.empty() && r.cut({0, 0, _w, _h}) == r);
    if (result == Result::Ok) {
      if (_g.looks) draw(c, parts, n);
      std::lock_guard l(_g.m);
      _g.picture = _picture.px;
    }
    if (result != Result::Ok) _shown.clear();
    _g.note({.what = Call::Present, .t = t, .r = parts, .n = n, .c = c, .result = result});
    _g.busy = false;
    return {.result = result, .t = now_s(), .expected = now_s() + 0.002, .id = ++_id};
  }
  bool gives_shown_times() const override { return true; }
  int64_t shown_at(uint64_t) override { return static_cast<int64_t>(now_s() * 1e9); }
  float refresh_hz() override { return _g.hz; }
  Path path() override { return _g.path; }

private:
  void copy(const uint8_t *rgba, size_t stride, const RectI &r) {
    for (int y = r.y0; y < r.y1; y++)
      for (int x = r.x0; x < r.x1; x++) {
        std::memcpy(&_ui.px[(size_t(y) * _w + x) * 4], rgba + y * stride + size_t(x) * 4, 4);
        if (!_not_named.empty()) _not_named[size_t(y) * _w + x] = 1;
      }
  }
  // The named parts drawn, and no other: then the glass is what all of it drawn anew would be. But for what is new in
  // the menu's image, which may be here before it is named.
  void draw(const Composition &c, const std::vector<RectI> &parts, int n) {
    std::vector<uint8_t> whole;
    compose_reference(c, _picture.pixels(), _layer.pixels(), _card.pixels(), _ui.pixels(), whole);
    if (n < 0 || _shown.size() != whole.size()) {
      CHECK(n < 0);
      _shown = whole;
      _not_named.assign(size_t(_w) * _h, 0);
      return;
    }
    for (const RectI &r : parts)
      for (int y = r.y0; y < r.y1; y++) {
        std::memcpy(&_shown[(size_t(y) * _w + r.x0) * 4], &whole[(size_t(y) * _w + r.x0) * 4], size_t(r.width()) * 4);
        std::fill_n(_not_named.begin() + y * _w + r.x0, r.width(), uint8_t(0));
      }
    for (size_t i = 0; i < _not_named.size(); i++)
      if (!_not_named[i] && std::memcmp(&_shown[i * 4], &whole[i * 4], 4) != 0) {
        if (_g.wrong++ == 0)
          std::fprintf(stderr, "a change at %d, %d of %d x %d was not named\n", int(i % _w), int(i / _w), _w, _h);
        return;
      }
  }

  Glass &_g;
  int _w, _h;
  Image _picture, _layer, _card, _ui;
  std::shared_ptr<const PictureLayer> _from;
  uint64_t _seen = 0, _id = 0;
  std::vector<uint8_t> _shown, _not_named;  // on the glass; pixels of the menu's image that are new and not named yet
};

static Screen::Factory on(Glass &g) {
  return [&g](const NativeWindow &w, int width, int height, bool, std::string &why) -> std::unique_ptr<Display> {
    CHECK(w.kind == NativeWindow::Kind::Offscreen && width > 0 && height > 0);
    if (g.no_display > 0) {
      g.no_display--;
      g.note({.what = Call::Make, .a = -1});
      why = "no graphics card";
      return nullptr;
    }
    return std::make_unique<MadeUp>(g, width, height);
  };
}

static const NativeWindow kWindow{.kind = NativeWindow::Kind::Offscreen};

// ---- what is shown ----

static std::mt19937 g_random(5);
static void noise(std::vector<uint8_t> &px, size_t from, size_t to) {
  for (size_t i = from; i < to; i++) px[i] = static_cast<uint8_t>(g_random());
}

// A camera: a picture of w x h, whose lines come new, every pixel another.
struct Camera {
  int w, h;
  std::vector<uint8_t> px = std::vector<uint8_t>(size_t(w) * h * 4);
  std::shared_ptr<const PictureLayer> layer = {};
  double t = 0;  // when the latest came
  uint64_t lines(Screen &s, int lo, int hi) {
    noise(px, size_t(lo) * w * 4, size_t(hi) * w * 4);
    t = now_s();
    return s.post(Frame{.data = px.data(), .width = w, .height = h, .y0 = lo, .y1 = hi, .times = {t - 0.004, t - 0.001},
                        .layer = layer});
  }
  uint64_t whole(Screen &s) { return lines(s, 0, h); }
  // ... and the display through with them
  uint64_t lines_up(Screen &s, Glass &g, int lo, int hi) {
    const int n = g.count(Call::Picture);
    const uint64_t id = lines(s, lo, hi);
    CHECK(until([&] { return g.count(Call::Picture) > n; }));
    g.quiet(5);
    return id;
  }
};

// The picture all the way up, and the loop at rest
static bool picture_up(Screen &s, Glass &g, Camera &cam) {
  CHECK(until([&] {
    cam.whole(s);
    nap(5);
    return g.last().gain == 1;
  }));
  return g.quiet(40);
}

struct Menu {
  int w, h;
  std::vector<uint8_t> px = std::vector<uint8_t>(size_t(w) * h * 4);
  // rectangle r of it anew: premultiplied, partly clear
  void paint(RectI r) {
    r = r.cut({0, 0, w, h});
    for (int y = r.y0; y < r.y1; y++)
      for (int x = r.x0; x < r.x1; x++) {
        uint8_t *p = &px[(size_t(y) * w + x) * 4];
        const uint32_t v = g_random();
        p[3] = static_cast<uint8_t>(v);
        for (int i = 0; i < 3; i++) p[i] = static_cast<uint8_t>((v >> (8 * i + 8) & 255) * p[3] / 255);
      }
  }
  void give(Screen &s, const std::vector<RectI> &r) {
    s.set_ui(px.data(), w, h, size_t(w) * 4, r.data(), static_cast<int>(r.size()));
  }
};

// ---- the cases ----

// A window with no picture: the card, with the channel's name, once. After that nothing is asked of the display at all.
static void idle_costs_nothing() {
  Glass g;
  Screen s(on(g));
  s.set_card_label("R8");
  s.attach(kWindow, 160, 120);
  CHECK(until([&] { return g.count(Call::Present) > 0; }) && g.quiet(60));
  CHECK(g.last().gain == 0 && !g.last().ui);
  const size_t calls = g.all().size();
  CHECK(g.count(Call::Card) == 1 && g.count(Call::Present) <= 2);
  // what is said again and is no news
  s.set_card_label("R8");
  s.set_vsync(false);
  s.set_view({});
  s.set_stage({});
  s.resize(160, 120);
  nap(300);
  CHECK(g.all().size() == calls);
  CHECK(s.status().display == "made up" && s.trouble().empty());
  // a picture that stands still, once it has faded in: the same, until it is stale
  Camera cam{40, 30};
  CHECK(picture_up(s, g, cam));
  g.forget();
  nap(300);
  const auto idle = [&] {
    const auto v = g.all();
    return std::none_of(v.begin(), v.end(), [&](const Call &c) { return c.t < cam.t + 1.1; });
  };
  CHECK(idle());
  // another name on the card, which is not to be seen: nothing is drawn, nor the card made
  s.set_card_label("F4");
  nap(50);
  CHECK(idle());
  CHECK(g.wrong == 0);
}

// Strips on every way of laying the picture out: what is named is enough (Glass::wrong), and not much more than that.
static void a_strip_draws_its_band() {
  struct Way {
    int w, h;  // the window
    ViewOpts view;
    Rect stage;
  };
  const Way ways[] = {
      {160, 120, {}, {}},                                       // three times as large
      {200, 97, {.aspect = 16.f / 9}, {}},                      // an odd height, bars at the sides
      {100, 160, {.fit = Fit::Crop}, {}},                       // its sides cut off
      {160, 90, {.fit = Fit::Stretch, .scale = 1.7f}, {}},      // top and bottom outside the window
      {160, 120, {.scale = 0.2f}, {}},                          // smaller than it is
      {30, 200, {.fit = Fit::Stretch}, {}},                     // narrower than it is, and taller
      {200, 120, {}, {63.5f, 10.25f, 120, 100}},                // beside the menu
  };
  for (const Way &way : ways) {
    Glass g;
    Screen s(on(g));
    s.set_view(way.view);
    s.set_stage(way.stage);
    s.attach(kWindow, way.w, way.h);
    Camera cam{48, 36};
    CHECK(picture_up(s, g, cam));
    const Composition c = g.last();
    for (int lo = 0; lo < cam.h; lo += 4) {
      const int hi = lo + 4;
      g.forget();
      CHECK((cam.lines_up(s, g, lo, hi) != 0) == (lo == cam.h - 4));  // (its number with the last)
      const auto p = g.all(Call::Present), up = g.all(Call::Picture);
      CHECK(up.size() == 1 && up[0].a == lo && up[0].b == hi);
      const float line = c.picture.h / static_cast<float>(cam.h), top = c.picture.y + static_cast<float>(lo) * line;
      const bool seen = top + 4 * line > c.clip.y && top < c.clip.y + c.clip.h;
      if (seen) CHECK(p.size() == 1);
      if (p.empty()) continue;  // outside the window: nothing to present
      CHECK(p[0].n == 1 && p[0].c == c);
      if (p[0].n != 1) continue;
      CHECK(p[0].r[0].height() <= static_cast<int>(std::ceil(8 * line)) + 4);
      CHECK(p[0].r[0].x0 >= std::lround(c.clip.x) && p[0].r[0].x1 <= std::lround(c.clip.x + c.clip.w));
    }
    // two strips apart are two bands
    if (way.view.scale == 1) {
      g.room = false;
      g.forget();
      cam.lines(s, 32, 36);
      cam.lines(s, 0, 4);
      nap(20);
      g.room = true;
      CHECK(until([&] { return g.count(Call::Present) > 0; }));
      const auto p = g.all(Call::Present);
      CHECK(p[0].n == 2 && p.size() == 1);
    }
    CHECK(g.wrong == 0);
  }
}

// HDZero's OSD: the lines of it that change are drawn anew wherever they lie, the picture's lines or not; so is all of
// the picture when the OSD comes or goes.
static void the_osd_draws_its_own() {
  Glass g;
  Screen s(on(g));
  s.attach(kWindow, 160, 120);
  Camera cam{40, 30};
  CHECK(picture_up(s, g, cam));
  const auto osd = std::make_shared<PictureLayer>(50, 64);
  const auto paint = [&](int lo, int hi) {
    return osd->draw(lo, hi, [](uint8_t *px, int from, int to) {
      for (int i = from * 50; i < to * 50; i++)
        if (g_random() % 3 == 0) std::memset(px + size_t(i) * 4, 255, 4);
    });
  };
  CHECK(paint(0, 64));
  cam.layer = osd;
  g.forget();
  cam.lines_up(s, g, 4, 8);
  CHECK(g.count(Call::Present) == 1 && g.last().gain == 1);
  g.forget();
  CHECK(paint(48, 56));  // far below the strip that comes with it
  cam.lines_up(s, g, 0, 4);
  const auto p = g.all(Call::Present);
  CHECK(p.size() == 1 && p[0].n == 2);
  cam.layer = nullptr;
  cam.lines_up(s, g, 4, 8);
  CHECK(g.wrong == 0);
}

// The display is behind: the lines are not taken before it has room, nobody who posts waits, and what came meanwhile
// goes up together, the newest of it.
static void strips_merge_behind_a_slow_display() {
  Glass g;
  Screen s(on(g));
  s.attach(kWindow, 160, 120);
  Camera cam{40, 30};
  CHECK(picture_up(s, g, cam));
  g.room = false;
  g.forget();
  double slowest = 0;
  for (int lo = 0; lo < 30; lo += 5) {
    const double t = now_s();
    cam.lines(s, lo, lo + 5);
    slowest = std::max(slowest, now_s() - t);
    nap(10);
  }
  CHECK(slowest < 0.02);
  CHECK(g.count(Call::Picture) == 0 && g.count(Call::Present) == 0 && g.count(Call::Room) >= 1);
  g.room = true;
  CHECK(until([&] { return g.count(Call::Present) == 1; }));
  g.quiet(10);
  std::vector<Call> v = g.all();
  std::erase_if(v, [](const Call &c) { return c.what == Call::Layer; });
  CHECK(v.size() >= 3 && v.back().what == Call::Present && v[v.size() - 2].what == Call::Picture &&
        v[v.size() - 3].what == Call::Room && v[v.size() - 3].b == 1);
  CHECK(g.count(Call::Picture) == 1 && v[v.size() - 2].a == 0 && v[v.size() - 2].b == 30);
  // one that has no room for longer than that does not have the picture pass for stale, nor is it asked without end
  g.room = false;
  g.forget();
  const int64_t up = s.picture_generation();
  for (int i = 0; i < 160; i++) cam.whole(s), nap(10);
  CHECK(s.picture_generation() == up && up % 2 == 1);
  CHECK(g.count(Call::Room) < 60 && g.count(Call::Present) == 0);
  g.room = true;
  CHECK(until([&] { return g.count(Call::Present) > 0; }));
  CHECK(g.shows(cam.px) && g.wrong == 0);
}

// A present that does not come back: everyone else goes on.
static void nobody_waits_for_a_present() {
  Glass g;
  Screen s(on(g));
  Menu menu{160, 120};
  s.attach(kWindow, 160, 120);
  Camera cam{40, 30};
  CHECK(picture_up(s, g, cam));
  g.stuck = true;
  cam.lines(s, 0, 5);
  nap(20);
  const double t = now_s();
  for (int i = 0; i < 20; i++) {
    cam.lines(s, 5, 10);
    s.set_stage({float(i), 0, 100, 100});
    s.set_view({.scale = 1 + 0.01f * float(i)});
    s.resize(150 + i, 100);
    s.set_card_label(i % 2 ? "R1" : "R2");
    s.set_vsync(i % 2 == 0);
    s.redraw();
    menu.paint({0, 0, 20, 20});
    menu.give(s, {{0, 0, 20, 20}});
    s.hold(1000);
    s.clear();
    static_cast<void>(s.status()), static_cast<void>(s.latency()), static_cast<void>(s.trouble());
  }
  CHECK(now_s() - t < 0.25);
  {
    std::lock_guard l(g.m);
    g.stuck = false;
  }
  g.cv.notify_all();
  CHECK(until([&] { return g.last().width == 169; }));  // the newest size, and none of those between
  CHECK(g.count(Call::Resize) == 1);
  CHECK(g.quiet(40) && g.wrong == 0);
}

// The display says when: strips wait for it and go up together; it is asked once for each present (one that names the
// compositor's next look would else put it off again and again). A picture that comes whole does not wait.
static void strips_wait_until_they_are_due() {
  Glass g;
  constexpr double kRefresh = 0.045, kMargin = 0.004;
  g.due = [](double now) { return (std::floor((now + kMargin) / kRefresh) + 1) * kRefresh - kMargin; };
  g.path = Path::Composited;
  g.hz = 22.2f;
  Screen s(on(g));
  s.attach(kWindow, 160, 120);
  Camera cam{40, 30};
  CHECK(picture_up(s, g, cam));
  g.forget();
  for (int i = 0; i < 200; i++) cam.lines(s, i % 6 * 5, i % 6 * 5 + 5), nap(4);
  g.quiet(90);
  const auto p = g.all(Call::Present);
  const double seconds = p.back().t - p.front().t;
  CHECK(p.size() >= 8 && double(p.size() - 1) <= seconds / kRefresh + 1.5);
  int late = 0;
  for (const Call &c : p) {
    const double past = std::fmod(c.t + kMargin, kRefresh);  // since the time it was due
    if (past > 0.010) late++;
  }
  CHECK(late <= int(p.size()) / 3);
  CHECK(g.count(Call::Due) <= int(p.size()) + 2);
  // right after a due time: a whole picture does not wait for the next one
  while (std::fmod(now_s() + kMargin, kRefresh) > 0.002) std::this_thread::yield();
  g.path = Path::Direct;
  g.forget();
  const double t = now_s();
  cam.whole(s);
  CHECK(until([&] { return g.count(Call::Present) > 0; }));
  CHECK(g.first(Call::Present).t - t < 0.02);
  CHECK(g.wrong == 0);
}

// A compositor that takes one frame a refresh gets one, also from a display that never says when.
static void composited_once_a_refresh() {
  Glass g;
  g.looks = false;
  g.path = Path::Composited;
  g.hz = 50;
  Screen s(on(g));
  s.attach(kWindow, 160, 120);
  Camera cam{40, 30};
  CHECK(picture_up(s, g, cam));
  g.forget();
  const double t = now_s();
  int posted = 0;
  for (; now_s() - t < 1; posted++) {
    cam.lines(s, posted % 6 * 5, posted % 6 * 5 + 5);
    if (posted % 7 == 0) s.set_stage({float(posted % 3), 0, 150, 120});
    nap(2);
  }
  const int n = g.count(Call::Present);
  CHECK(n >= std::min(35, posted / 4) && n <= 52);
  // straight to the screen: each strip as it comes, five times as often
  g.path = Path::Direct;
  nap(50);
  g.forget();
  const double t1 = now_s();
  for (posted = 0; now_s() - t1 < 0.5; posted++) cam.lines(s, posted % 6 * 5, posted % 6 * 5 + 5), nap(4);
  CHECK(g.count(Call::Present) >= std::min(45, posted / 2));
}

// Where a present takes a refresh and pictures come whole, a menu that moves goes up with them and holds none of them
// up; with no picture to come it goes by itself.
static void the_menu_goes_up_with_whole_pictures() {
  Glass g;
  g.looks = false;
  g.path = Path::Composited;
  g.hz = 50;
  Screen s(on(g));
  s.attach(kWindow, 160, 120);
  Camera cam{40, 30};
  Menu menu{160, 120};
  menu.paint({0, 0, 160, 120});
  menu.give(s, {{0, 0, 160, 120}});
  CHECK(picture_up(s, g, cam));
  g.forget();
  // 50 pictures a second, and the menu changed 7 ms after every third
  std::vector<double> posted;
  for (double next = now_s(); posted.size() < 60; next += 0.02) {
    while (now_s() < next) nap(1);
    cam.whole(s);
    posted.push_back(cam.t);
    if (posted.size() % 3) continue;
    nap(7);
    menu.paint({5, 5, 25, 25});
    menu.give(s, {{5, 5, 25, 25}});
  }
  g.quiet(60);
  const auto presents = g.all(Call::Present);
  CHECK(presents.size() >= 50 && presents.size() <= 65);
  int held = 0;
  for (const double t : posted) {
    const auto p = std::find_if(presents.begin(), presents.end(), [t](const Call &c) { return c.t >= t; });
    held += p == presents.end() || p->t - t > 0.005;
  }
  CHECK(held <= 12);
  // the last picture was a while ago
  g.forget();
  const double t = now_s();
  menu.paint({5, 5, 25, 25});
  menu.give(s, {{5, 5, 25, 25}});
  CHECK(until([&] { return g.count(Call::Present) > 0; }));
  CHECK(g.first(Call::Present).t - t < 0.03);
}

// No frame for 1.2 s: the picture fades into the card over half a second, dimming, and is counted as gone when that
// begins. It comes back four times as fast.
static void a_stale_picture_fades() {
  Glass g;
  g.looks = false;
  Screen s(on(g));
  s.attach(kWindow, 160, 120);
  Camera cam{40, 30};
  CHECK(s.picture_generation() == 0);
  cam.whole(s);
  CHECK(until([&] { return s.picture_generation() == 1; }));
  CHECK(picture_up(s, g, cam));
  g.forget();
  const double t = now_s();
  cam.whole(s);
  CHECK(until([&] { return s.picture_generation() == 2; }));
  const double gone = now_s() - t;
  CHECK(gone > 1.15 && gone < 1.4);
  CHECK(until([&] { return g.last().gain == 0 && g.count(Call::Present) > 3; }));
  const auto p = g.all(Call::Present);
  size_t first = 0;
  while (first < p.size() && p[first].c.gain == 1) first++;
  CHECK(first < p.size());
  const double fade = p.back().t - p[first].t;
  CHECK(fade > 0.35 && fade < 0.9);
  CHECK(p.size() - first > 15);  // in steps
  for (size_t i = first + 1; i < p.size(); i++) CHECK(p[i].c.gain < p[i - 1].c.gain && p[i].n < 0);
  CHECK(std::fabs(p[p.size() - 2].c.bright - 0.6f) < 0.01f);
  CHECK(g.quiet(60));  // and no more of it
  g.forget();
  const double back = now_s();
  while (g.last().gain < 1 && now_s() - back < 2) cam.whole(s), nap(3);
  const double up = now_s() - back;
  CHECK(up > 0.08 && up < 0.35);
  CHECK(s.picture_generation() == 3);
}

// hold(): the picture stays, dimmed once it is stale, and clear() does nothing. It goes when the time is over; a frame
// ends the hold.
static void a_held_picture_stays() {
  Glass g;
  g.looks = false;
  Screen s(on(g));
  s.attach(kWindow, 160, 120);
  Camera cam{40, 30};
  CHECK(picture_up(s, g, cam));
  const double t = now_s();
  s.hold(2000);
  s.clear();
  nap(1700);
  CHECK(s.picture_generation() == 1);
  CHECK(g.last().gain == 1 && std::fabs(g.last().bright - 0.6f) < 0.01f);
  CHECK(until([&] { return s.picture_generation() == 2; }));
  CHECK(std::fabs(now_s() - t - 2) < 0.2);
  CHECK(until([&] { return g.last().gain == 0; }));
  // a frame during the hold: live again, bright, and clear() works
  CHECK(picture_up(s, g, cam));
  s.hold(5000);
  cam.whole(s);
  nap(50);
  s.clear();
  CHECK(until([&] { return s.picture_generation() == 4; }, 500));
  CHECK(until([&] { return g.last().gain == 0; }, 500));
  // hold(0): no longer. A picture that is stale by then goes at once
  nap(130);
  CHECK(picture_up(s, g, cam));
  s.hold(60000);
  nap(1300);
  CHECK(s.picture_generation() == 5);
  s.hold(0);
  CHECK(until([&] { return s.picture_generation() == 6; }, 500));
}

// clear(): the card at once, not faded; the old picture's frames that are still on their way are refused, and none of
// its pixels are in the next one.
static void clear_takes_it_away() {
  Glass g;
  Screen s(on(g));
  s.attach(kWindow, 160, 120);
  Camera cam{40, 30};
  CHECK(picture_up(s, g, cam));
  g.forget();
  const double t = now_s();
  s.clear();
  CHECK(until([&] { return g.count(Call::Present) > 0; }));
  CHECK(g.last().gain == 0 && s.picture_generation() == 2);
  CHECK(cam.whole(s) == 0);
  if (now_s() - t < 0.1) CHECK(s.picture_generation() == 2);
  while (now_s() - t < 0.13) nap(1);
  g.forget();
  Camera next{40, 30};
  next.lines(s, 0, 5);  // a strip: the rest of the picture has not come yet
  CHECK(until([&] { return g.count(Call::Picture) > 0; }));
  CHECK(g.first(Call::Picture).a == 0 && g.first(Call::Picture).b == 30);  // black, not the old one's
  CHECK(until([&] { return s.picture_generation() == 3; }));
  // gone and back between two looks: both are counted
  CHECK(picture_up(s, g, cam));
  g.stuck = true;
  cam.whole(s);
  nap(20);
  s.clear();
  nap(130);
  cam.whole(s);
  {
    std::lock_guard l(g.m);
    g.stuck = false;
  }
  g.cv.notify_all();
  CHECK(until([&] { return s.picture_generation() == 5; }));
  CHECK(g.quiet(40) && g.wrong == 0);
}

// The menu: over the picture once all of its image is there, then only what changed; off at once; and one that opens
// again does not show what it was before.
static void the_menu_draws_what_changed() {
  Glass g;
  Screen s(on(g));
  s.attach(kWindow, 160, 120);
  Camera cam{40, 30};
  CHECK(picture_up(s, g, cam));
  Menu menu{160, 120};
  menu.paint({0, 0, 160, 120});
  menu.give(s, {});  // (the first is all new, whatever is said)
  CHECK(until([&] { return g.last().ui; }) && g.quiet(20));
  g.forget();
  menu.paint({10, 20, 30, 40});
  menu.paint({100, 90, 170, 130});
  menu.give(s, {{10, 20, 30, 40}, {100, 90, 170, 130}});  // (one reaches over the edge)
  CHECK(until([&] { return g.count(Call::Present) > 0; }) && g.quiet(20));
  std::vector<RectI> named;
  for (const Call &c : g.all(Call::Present)) {
    CHECK(c.n > 0);
    named.insert(named.end(), c.r.begin(), c.r.end());
  }
  const auto has = [&](const RectI &r) {
    return std::any_of(named.begin(), named.end(), [&](const RectI &o) { return o == r; });
  };
  CHECK(named.size() == 2 && has({10, 20, 30, 40}) && has({100, 90, 160, 120}));
  // many small ones, more than are told apart
  for (int i = 0; i < 30; i++) {
    const RectI r{i * 5, i * 3, i * 5 + 4, i * 3 + 3};
    menu.paint(r);
    menu.give(s, {r});
  }
  CHECK(g.quiet(20));
  g.forget();
  s.set_ui(nullptr, 0, 0, 0, nullptr, 0);
  CHECK(until([&] { return g.count(Call::Present) > 0; }));
  CHECK(!g.last().ui);
  g.quiet(20);
  g.forget();
  menu.paint({0, 0, 160, 120});
  menu.give(s, {});
  CHECK(until([&] { return g.last().ui; }) && g.quiet(20));
  for (const Call &c : g.all()) {
    if (c.what == Call::Ui) break;
    CHECK(!(c.what == Call::Present && c.c.ui));
  }
  CHECK(g.wrong == 0);
}

// A large image of the menu goes up in pieces, and strips that come meanwhile do not wait for more than one of them.
// The menu is shown when all of it is there.
static void a_large_menu_does_not_hold_up_strips() {
  Glass g;
  g.looks = false;
  constexpr int kW = 2560, kH = 1440;
  Screen s(on(g));
  Menu menu{kW, kH};
  std::fill(menu.px.begin(), menu.px.end(), uint8_t(128));
  s.attach(kWindow, kW, kH);
  Camera cam{48, 36};
  menu.give(s, {});
  CHECK(picture_up(s, g, cam));
  g.forget();
  std::atomic<bool> stop{false};
  int posted = 0;
  std::thread strips([&] {
    for (; !stop; posted++) {
      cam.lines(s, posted % 9 * 4, posted % 9 * 4 + 4);
      std::this_thread::sleep_for(std::chrono::microseconds(500));
    }
  });
  for (int i = 0; i < 20; i++) {
    menu.give(s, {{0, 0, kW, kH}});
    nap(20);
  }
  stop = true;
  strips.join();
  CHECK(g.quiet(20));
  int largest = 0, pieces = 0;
  for (const Call &c : g.all(Call::Ui)) pieces++, largest = std::max(largest, c.r[0].width() * c.r[0].height() * 4);
  CHECK(pieces >= 15 && largest <= 1 << 20);
  const auto p = g.all(Call::Present);
  int with_menu = 0;
  for (const Call &c : p)
    for (const RectI &r : c.r) with_menu += r == RectI{0, 0, kW, kH};
  CHECK(with_menu >= 1 && with_menu <= 20);
  CHECK(int(p.size()) >= std::min(100, posted / 4));
  // with no picture coming: every piece up, then one present
  g.forget();
  menu.give(s, {{0, 0, kW, kH}});
  CHECK(until([&] { return g.count(Call::Present) > 0; }) && g.quiet(20));
  CHECK(g.count(Call::Ui) == 15 && g.count(Call::Present) == 1);
  // a display that takes its time over each piece: a strip that comes meanwhile waits for the one under way, not more
  g.forget();
  g.ui_us = 10000;
  menu.give(s, {{0, 0, kW, kH}});
  for (int i = 1; i <= 10; i++) {
    CHECK(until([&] { return g.count(Call::Ui) >= i; }));
    const int presents = g.count(Call::Present);
    const size_t from = g.all().size();
    cam.lines(s, 4, 8);
    CHECK(until([&] { return g.count(Call::Present) > presents; }));
    const auto v = g.all();
    int before = 0;  // the piece under way, and one that ended just before the strip came
    for (size_t k = from; k < v.size() && v[k].what != Call::Present; k++) before += v[k].what == Call::Ui;
    CHECK(before <= 2);
  }
  CHECK(until([&] { return g.count(Call::Ui) == 15; }) && g.quiet(30));
}

// The window's size: the newest counts, all is drawn anew with no picture coming, and the menu that is not made for it
// yet keeps its place. Nothing is drawn for a window of no size, and all of it when it is back.
static void a_resized_window_is_drawn_again() {
  Glass g;
  Screen s(on(g));
  s.attach(kWindow, 160, 120);
  Menu menu{160, 120};
  menu.paint({0, 0, 160, 120});
  menu.give(s, {});
  CHECK(until([&] { return g.last().ui; }) && g.quiet(20));
  g.forget();
  for (const int w : {150, 140, 130, 200}) s.resize(w, 90);
  CHECK(until([&] { return g.last().width == 200; }));
  CHECK(g.quiet(20) && g.last().height == 90 && g.last().ui && g.last().gain == 0);
  Menu wide{200, 90};
  wide.paint({0, 0, 200, 90});
  wide.give(s, {{0, 0, 1, 1}});  // (another size is all new)
  CHECK(g.quiet(20));
  g.forget();
  s.redraw();
  CHECK(until([&] { return g.count(Call::Present) > 0; }) && g.quiet(20));
  CHECK(g.count(Call::Present) == 1 && g.first(Call::Present).n < 0);
  g.forget();
  s.resize(0, 0);
  nap(20);
  CHECK(g.all().empty());
  s.resize(200, 90);  // the size it had, and yet nothing of it is left on the window
  CHECK(until([&] { return g.count(Call::Present) > 0; }) && g.quiet(20));
  CHECK(g.first(Call::Present).n < 0);
  g.forget();
  s.resize(0, 0);
  Camera cam{40, 30};
  for (int i = 0; i < 20; i++) cam.whole(s), nap(5);
  CHECK(g.count(Call::Present) == 0 && g.count(Call::Resize) == 0);
  CHECK(s.picture_generation() == 1);
  s.resize(200, 90);
  CHECK(until([&] { return g.count(Call::Present) > 0; }));
  CHECK(g.first(Call::Present).n < 0 && g.shows(cam.px));
  // the view, the stage: also with nothing coming
  CHECK(until([&] { return g.last().gain == 1; }) && g.quiet(30));
  g.forget();
  s.set_stage({50, 0, 150, 90});
  CHECK(until([&] { return g.last().clip == Rect{50, 0, 150, 90}; }, 500));
  s.set_view({.aspect = 1});
  CHECK(until([&] { return g.last().picture == Rect{80, 0, 90, 90}; }, 500));
  for (const Call &c : g.all(Call::Present)) CHECK(c.n < 0);
  s.set_vsync(true);
  CHECK(until([&] { return g.count(Call::Vsync) == 1; }, 500));
  CHECK(g.wrong == 0);
}

// Nothing was shown: all of it next time, tried again by itself, less and less often; at once when the window is there
// again.
static void a_skipped_present_is_made_good() {
  Glass g;
  Screen s(on(g));
  s.attach(kWindow, 160, 120);
  Camera cam{40, 30};
  CHECK(picture_up(s, g, cam));
  g.result = Result::Skipped;
  g.forget();
  const double t = now_s();
  while (now_s() - t < 1) cam.whole(s), nap(3);
  const int tries = g.count(Call::Present);
  CHECK(tries >= 5 && tries <= 14);
  CHECK(s.trouble().empty() && s.picture_generation() == 1);
  g.result = Result::Ok;
  g.forget();
  s.redraw();
  CHECK(until([&] { return g.count(Call::Present) > 0; }, 100));
  CHECK(g.first(Call::Present).n < 0 && g.shows(cam.px));
  // once only, and nothing comes after it
  CHECK(g.quiet(30));
  g.result = Result::Skipped;
  g.forget();
  cam.lines(s, 0, 5);
  CHECK(until([&] { return g.count(Call::Present) >= 1; }));
  g.result = Result::Ok;
  CHECK(until([&] { return g.latest(Call::Present).result == Result::Ok; }, 400));
  CHECK(g.last().gain == 1 && g.latest(Call::Present).n < 0);
  CHECK(g.wrong == 0);
}

// The device is gone, or there is none: another display a little later, not in a busy loop, with everything on it.
static void a_lost_display_is_made_again() {
  Glass g;
  Screen s(on(g));
  s.attach(kWindow, 160, 120);
  Menu menu{160, 120};
  menu.paint({0, 0, 160, 120});
  menu.give(s, {});
  Camera cam{40, 30};
  cam.layer = std::make_shared<PictureLayer>(20, 16);
  CHECK(picture_up(s, g, cam));
  g.forget();
  g.no_display = 2;
  g.result = Result::Lost;
  cam.lines(s, 0, 5);
  CHECK(until([&] { return g.count(Call::Gone) == 1; }));
  g.result = Result::Ok;
  CHECK(until([&] { return !s.trouble().empty(); }));
  CHECK(until([&] { return s.trouble() == "no graphics card"; }));
  CHECK(s.status().display.empty());
  while (g.count(Call::Make) < 3 && now_s() - g.first(Call::Gone).t < 3) cam.whole(s), nap(5);
  const auto made = g.all(Call::Make);
  CHECK(made.size() == 3 && made[2].a == 160);
  if (made.size() == 3) {
    const double lost = g.first(Call::Gone).t;
    CHECK(made[0].t - lost > 0.08 && made[1].t - made[0].t > 0.18 && made[2].t - made[1].t > 0.36);
  }
  CHECK(until([&] { return g.last().ui && s.trouble().empty(); }));
  CHECK(picture_up(s, g, cam));
  CHECK(g.last().ui && s.status().display == "made up" && s.picture_generation() == 1);
  // ... also with no line of it coming any more
  g.quiet(30);
  g.forget();
  g.result = Result::Lost;
  s.redraw();
  CHECK(until([&] { return g.count(Call::Gone) == 1; }));
  g.result = Result::Ok;
  CHECK(until([&] { return g.last().gain == 1 && g.latest(Call::Present).result == Result::Ok; }, 1000));
  CHECK(g.shows(cam.px));
  // one that is lost again and again
  g.result = Result::Lost;
  g.forget();
  const double t = now_s();
  while (now_s() - t < 1.2) cam.whole(s), nap(3);
  CHECK(g.count(Call::Make) >= 2 && g.count(Call::Make) <= 5);
  g.result = Result::Ok;
  CHECK(until([&] { return s.trouble().empty() && s.status().display == "made up"; }));
  CHECK(g.wrong == 0);
}

// attach() and detach() come back when the window is let go, and no display is left on it. Also out of the middle of a
// present that takes its time, and with no window ever.
static void a_window_is_let_go() {
  {
    Screen none{[](const NativeWindow &, int, int, bool, std::string &) {
      CHECK(!"no window, and yet a display");
      return std::unique_ptr<Display>();
    }};
    Camera cam{40, 30};
    for (int i = 0; i < 10; i++) cam.whole(none), nap(2);
    CHECK(until([&] { return none.picture_generation() == 1; }));
    none.detach();
  }
  Glass g;
  g.present_us = 30000;
  Camera cam{40, 30};
  {
    Screen s(on(g));
    for (int i = 0; i < 10; i++) {
      s.attach(kWindow, 160 + i, 120);
      for (int k = 0; k < 4; k++) cam.whole(s), nap(3);
      CHECK(g.latest(Call::Make).a == 160 + i);
      const double t = now_s();
      if (i % 3 == 2) s.attach(kWindow, 100, 100);  // another window straight after it
      else s.detach();
      CHECK(now_s() - t < 0.5);
      if (i % 3 != 2) CHECK(g.count(Call::Make) == g.count(Call::Gone));
    }
    s.attach(kWindow, 160, 120);
    cam.whole(s);
  }
  CHECK(g.count(Call::Make) == g.count(Call::Gone));
}

#ifdef _WIN32
// A present may send the window's thread a message and wait for the answer (DXGI may): that thread, waiting in detach()
// or in the destructor, must still answer. What was posted to it stays in its queue.
static std::atomic<int> g_answers{0};
static void a_present_may_ask_the_windows_thread() {
  g_answers = 0;
  WNDCLASSW cls{};
  cls.lpfnWndProc = [](HWND w, UINT m, WPARAM a, LPARAM b) -> LRESULT {
    if (m == WM_APP) return ++g_answers;
    return DefWindowProcW(w, m, a, b);
  };
  cls.hInstance = GetModuleHandleW(nullptr);
  cls.lpszClassName = L"fpvdroid test";
  RegisterClassW(&cls);
  const HWND w = CreateWindowW(cls.lpszClassName, L"", 0, 0, 0, 10, 10, HWND_MESSAGE, nullptr, cls.hInstance, nullptr);
  CHECK(w != nullptr);
  Glass g;
  std::atomic<int> asked{0};
  g.in_present = [&] {
    asked++;
    SendMessageW(w, WM_APP, 0, 0);
  };
  Camera cam{40, 30};
  for (int i = 0; i < 4; i++) {
    const double t = now_s();
    {
      Screen s(on(g));
      s.attach(kWindow, 160, 120);
      const int before = asked;
      CHECK(until([&] { return asked > before; }));  // the present stands in the middle of its question: nobody answers
      PostMessageW(w, WM_APP + 1, 0, 0);
      if (i % 2) s.detach();
    }
    CHECK(now_s() - t < 3);  // (unanswered it is five: Impl::wait_for_render)
  }
  CHECK(g_answers == asked);
  MSG m;
  int posted = 0;
  while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) posted += m.message == WM_APP + 1;
  CHECK(posted == 4);
  DestroyWindow(w);
}
#endif

// The test card moves, in place of what the decoder sends, which counts again after it.
static void the_test_card_is_a_picture() {
  Glass g;
  g.looks = false;
  Screen s(on(g));
  s.attach(kWindow, 160, 120);
  Camera cam{40, 30};
  s.test_card(true);
  s.test_card(true);
  CHECK(until([&] { return s.picture_generation() == 1; }));
  CHECK(cam.whole(s) == 0);
  const int n = g.count(Call::Picture);
  CHECK(until([&] { return g.count(Call::Picture) > n + 5; }));
  CHECK(g.latest(Call::Picture).b == 484);
  s.test_card(false);
  s.test_card(false);
  CHECK(cam.whole(s) != 0);
  CHECK(until([&] { return g.latest(Call::Picture).b == 30; }));
  s.test_card(true);  // (and the end with it on)
}

// The figures: presents a second, their time, the picture's delay, how it reaches the screen; the line for the log.
static std::mutex g_log_m;
static std::string g_log;
static void it_says_how_it_does() {
  set_log_sink([](LogLevel, const char *line) {
    std::lock_guard l(g_log_m);
    g_log += line;
    g_log += '\n';
  });
  Glass g;
  g.present_us = 2000;
  g.looks = false;
  Screen s(on(g));
  s.attach(kWindow, 160, 120);
  Camera cam{40, 30};
  const double t = now_s();
  while (now_s() - t < 2.6) cam.whole(s), nap(9);
  const Screen::Status st = s.status();
  CHECK(st.path == Path::Direct && st.refresh_hz == 240 && st.presents > 30 && st.presents < 140);
  CHECK(st.draw_ms >= 2 && st.draw_slow_ms >= st.draw_ms && st.draw_ms < 20);
  const LatencyStats delay = s.latency();
  CHECK(delay.refresh_hz == 240 && delay.front);
  CHECK(delay.handed.top > 0 && delay.displayed.top > 0);
  while (now_s() - t < 12) cam.whole(s), nap(9);
  nap(1100);
  CHECK(until([&] { return s.status().presents == 0; }, 4000));  // the fade's, and then none
  std::lock_guard l(g_log_m);
  CHECK(g_log.find("made up, 160 x 120") != std::string::npos);
  CHECK(g_log.find("presents in 1.") != std::string::npos && g_log.find("; direct, ") != std::string::npos);
  set_log_sink(nullptr);
}

// Everybody at once, for a few seconds: strips and whole pictures, sizes, stages, menus on and off, holds, windows. At
// the end, when it is quiet, what is on the glass is the last of everything.
static void everybody_at_once() {
  Glass g;
  std::atomic<bool> stop{false};
  std::atomic<int> posts{0};
  int w = 160, h = 120;
  Menu menu{w, h};
  {
    Screen s(on(g));
    s.attach(kWindow, w, h);
    std::thread decoder([&] {
      std::vector<uint8_t> px(64 * 48 * 4);
      const auto osd = std::make_shared<PictureLayer>(32, 24);
      std::minstd_rand rnd(1);
      for (int i = 0; !stop; i++) {
        const int ph = i / 900 % 2 ? 48 : 36, n = i % 97 == 0 ? ph : 4, lo = n == ph ? 0 : i % (ph / 4) * 4;
        for (int k = lo * 64 * 4; k < (lo + n) * 64 * 4; k++) px[size_t(k)] = static_cast<uint8_t>(rnd());
        if (i % 5 == 0) osd->draw(i % 24, i % 24 + 1, [&](uint8_t *p, int a, int) { p[a * 32 * 4 + 3] = 255; });
        const double t = now_s();
        s.post(Frame{.data = px.data(), .width = 64, .height = ph, .y0 = lo, .y1 = lo + n, .times = {t, t},
                     .layer = i / 300 % 2 ? osd : nullptr});
        posts++;
        while (now_s() < t + 300e-6) std::this_thread::yield();  // (a sleep may be 15 ms)
      }
    });
    std::thread session([&] {
      for (int i = 0; !stop; i++) {
        s.set_view({.aspect = i % 2 ? 4.f / 3 : 16.f / 9, .fit = Fit(i % 3), .scale = i % 5 ? 1.f : 1.3f});
        s.set_card_label(i % 4 ? "R1" : "");
        if (i % 60 == 0) s.clear();
        if (i % 11 == 0) s.hold(30);
        if (i % 23 == 0) g.result = Result::Skipped;
        if (i % 23 == 1) g.result = Result::Ok;
        if (i % 130 == 40) g.result = Result::Lost;
        if (i % 130 == 41) g.result = Result::Ok;
        if (i % 9 == 0) g.room = false;
        if (i % 9 == 1) g.room = true;
        g.path = i / 10 % 2 ? Path::Composited : Path::Direct;
        static_cast<void>(s.status()), static_cast<void>(s.latency()), static_cast<void>(s.trouble());
        nap(7);
      }
      g.result = Result::Ok;
      g.room = true;
    });
    const double t = now_s();
    double slowest = 0;
    for (int i = 0; now_s() - t < 4; i++) {
      const double a = now_s();
      if (i % 20 == 19) {
        w = 100 + int(g_random() % 60), h = 60 + int(g_random() % 60);
        s.resize(w, h);
        menu = Menu{w, h};
        menu.paint({0, 0, w, h});
        menu.give(s, {});
        s.set_stage({float(w) / 4, 0, float(w) * 0.75f, float(h)});
      } else if (i % 50 == 5) {
        s.set_ui(nullptr, 0, 0, 0, nullptr, 0);
      } else {
        const int x = int(g_random() % 60), y = int(g_random() % 40);
        const RectI r{x, y, x + 30, y + 15};
        menu.paint(r);
        menu.give(s, {r});
      }
      if (i % 200 != 60) slowest = std::max(slowest, now_s() - a);
      if (i % 200 == 60) {
        s.attach(kWindow, w, h);
        s.redraw();
      }
      nap(3);
    }
    stop = true;
    decoder.join();
    session.join();
    s.hold(0);
    menu.paint({0, 0, w, h});
    menu.give(s, {{0, 0, w, h}});
    Camera cam{40, 30};
    nap(130);
    CHECK(until([&] {
      cam.whole(s);
      nap(5);
      const Composition c = g.last();
      return c.gain == 1 && c.width == w && c.height == h && c.ui && s.trouble().empty();
    }, 6000));
    CHECK(g.quiet(100));
    CHECK(s.picture_generation() % 2 == 1);
    std::printf("  %d posts, %d presents, %d displays; the slowest call of the main thread's %.1f ms\n", posts.load(),
                g.count(Call::Present), g.count(Call::Make), slowest * 1e3);
  }
  CHECK(g.count(Call::Gone) == [&] {
    int made = 0;
    for (const Call &c : g.all(Call::Make)) made += c.a > 0;
    return made;
  }());
}

// A change that comes while the pieces of a larger one are still going up has its turn after them: it may be the last
// there is for a long time.
static void a_change_behind_a_large_one_goes_up_too() {
  Glass g;
  g.looks = false;
  constexpr int kW = 2560, kH = 1440;
  Screen s(on(g));
  Menu menu{kW, kH};
  s.attach(kWindow, kW, kH);
  menu.give(s, {});
  CHECK(until([&] { return g.last().ui; }) && g.quiet(40));
  g.forget();
  g.ui_us = 2000;
  menu.give(s, {{0, 0, kW, kH}});
  CHECK(until([&] { return g.count(Call::Ui) >= 2; }));
  const RectI top{0, 0, kW, 20};  // (in a piece that is up already)
  menu.give(s, {top});
  CHECK(until([&] {
    const Call last = g.latest(Call::Ui);
    return last.n == 1 && last.r[0] == top;
  }));
  CHECK(g.quiet(20));
  CHECK(g.count(Call::Ui) == 16);  // the large one's 15, and this
  const Call shown = g.latest(Call::Present);
  CHECK(shown.n == 1 && shown.r[0] == top);
}

struct Case {
  const char *name;
  void (*run)();
  int goes = 3;  // nearly all look at the clock, and the machine may be busy with something else
};
#define CASE(f, ...) Case{#f, f __VA_OPT__(,) __VA_ARGS__}
static const Case kCases[] = {
    CASE(idle_costs_nothing),
    CASE(a_strip_draws_its_band),
    CASE(the_osd_draws_its_own),
    CASE(strips_merge_behind_a_slow_display),
    CASE(nobody_waits_for_a_present),
    CASE(strips_wait_until_they_are_due),
    CASE(composited_once_a_refresh),
    CASE(the_menu_goes_up_with_whole_pictures),
    CASE(a_stale_picture_fades),
    CASE(a_held_picture_stays),
    CASE(clear_takes_it_away),
    CASE(the_menu_draws_what_changed),
    CASE(a_large_menu_does_not_hold_up_strips),
    CASE(a_change_behind_a_large_one_goes_up_too),
    CASE(a_resized_window_is_drawn_again),
    CASE(a_skipped_present_is_made_good),
    CASE(a_lost_display_is_made_again),
    CASE(a_window_is_let_go),
#ifdef _WIN32
    CASE(a_present_may_ask_the_windows_thread),
#endif
    CASE(the_test_card_is_a_picture),
    CASE(it_says_how_it_does),
    CASE(everybody_at_once, 1),  // (what goes wrong here may not do so a second time)
};

int main(int argc, char **argv) {
#ifdef _WIN32
  timeBeginPeriod(1);  // as the app has them: a millisecond's sleep is else 15
#endif
  for (const Case &c : kCases) {
    bool wanted = argc < 2;
    for (int i = 1; i < argc; i++) wanted |= std::strcmp(argv[i], c.name) == 0;
    if (!wanted) continue;
    const int failed = g_failed;
    const double t = now_s();
    for (int go = c.goes; go > 0; go--) {
      g_failed = failed;
      c.run();
      if (g_failed == failed) break;
    }
    std::printf("%s %s (%.1f s)\n", g_failed == failed ? "ok  " : "FAIL", c.name, now_s() - t);
    std::fflush(stdout);
  }
  std::printf("%d checks, %d failed\n", g_checks.load(), g_failed.load());
  return g_failed ? 1 : 0;
}
