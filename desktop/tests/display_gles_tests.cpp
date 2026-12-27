// The Linux Display's own parts (what it draws is display_tests.cpp's to hold against the reference): when a present is
// handed to a compositor that takes one a refresh; what has to be drawn of buffers that go round; and the display
// through a real EGL window on an X server, where there is one. (Wayland: display_wayland_tests.cpp.)
#ifndef __linux__
int main() { return 77; }
#else
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#undef None  // display.h has a name of its own like that

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <random>
#include <string>
#include <vector>

#include "display/display.h"
#include "display/pacer_gles.h"
#include "display/parts_gles.h"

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

std::mt19937 rng(11);
double between(double lo, double hi) { return std::uniform_real_distribution<double>(lo, hi)(rng); }
int upto(int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); }

// ---- the pacer, against a compositor that puts on the screen with a refresh what came `deadline` before it ----
struct Compositor {
  const char *what;
  double hz, deadline, wavers;  // s; wavers: the deadline is up to this much earlier, by chance
  double later_deadline = 0;    // from half of the time on (0: the same)
  double learns = 0;            // ... and this long to find that out
  double busy = 0;              // of the presents, the share that begin up to 6 ms after their time (other work)
};

struct Outcome {
  double fresh = 0;    // the share of the refreshes that showed something new
  double missed = 0;   // the share of presents that came too late for the refresh the pacer named
  double spare = 0;    // how much sooner than needed they were begun, ms, on average
};

Outcome run(const Compositor &k) {
  constexpr double kStrip = 1 / 480., kDraws = 0.3e-3, kSeconds = 60, kWarm = 5;
  const double R = 1 / k.hz;
  FramePacer pacer;
  struct Commit {
    uint64_t id;
    double at;
  };
  struct Answer {
    double when, shown;
    uint64_t id;
  };
  std::deque<Commit> commits;
  std::deque<Answer> answers;
  struct Present {
    double began, expected, shown = 0;
  };
  std::vector<Present> presents{{}};
  double next_refresh = R;
  int refreshes = 0, fresh = 0;
  const double strange = 12345.678;  // (the clock does not start with the refreshes)

  // the compositor's and the display's side, as far as `t`
  const auto until = [&](double t) {
    while (next_refresh - 3 * R < t) {  // (a frame may be begun two refreshes ahead)
      const double base = k.later_deadline > 0 && next_refresh > kSeconds / 2 ? k.later_deadline : k.deadline;
      const double look = next_refresh - base - between(0, k.wavers);
      if (look > t) break;
      const Commit *last = nullptr;
      for (const Commit &c : commits)
        if (c.at <= look) last = &c;
      if (last) {
        const uint64_t id = last->id;
        for (; commits.front().id != id; commits.pop_front()) answers.push_back({next_refresh, -1, commits.front().id});
        commits.pop_front();
        answers.push_back({next_refresh, next_refresh, id});
        presents[id].shown = next_refresh;
      }
      if (next_refresh > kWarm) refreshes++, fresh += last != nullptr;
      next_refresh += R;
    }
    while (!answers.empty() && answers.front().when < t) {
      const Answer a = answers.front();
      answers.pop_front();
      if (a.shown < 0) pacer.dropped(a.id);
      else pacer.shown(a.id, strange + a.shown, R);
    }
  };

  for (double t = 0; t < kSeconds;) {
    until(t);
    double begin = t;
    if (const double due = pacer.due(strange + t) - strange; due > t) {
      begin = due + between(0, between(0, 1) < k.busy ? 6e-3 : 0.1e-3);  // (the thread wakes a little late)
      until(begin);
      CHECK(pacer.due(strange + begin) <= strange + begin, "%s: put off again when its time had come", k.what);
    }
    const uint64_t id = presents.size();
    const double at = pacer.presented(id, strange + begin);
    presents.push_back({begin, at > 0 ? at - strange : 0});
    commits.push_back({id, begin + kDraws});
    t = std::max(begin + kDraws, (std::floor(begin / kStrip) + 1) * kStrip);
  }

  Outcome o;
  int n = 0;
  for (const Present &p : presents) {
    if (p.began < kWarm || p.began > kSeconds - 1) continue;
    if (k.later_deadline > 0 && p.began > kSeconds / 2 - 1 && p.began < kSeconds / 2 + k.learns) continue;
    n++;
    o.missed += p.shown > p.expected + R / 2 || p.shown == 0;
    const double base = k.later_deadline > 0 && p.began > kSeconds / 2 ? k.later_deadline : k.deadline;
    o.spare += ((p.expected - base - k.wavers) - (p.began + kDraws)) * 1e3;
  }
  o.missed /= n, o.spare /= n;
  o.fresh = static_cast<double>(fresh) / refreshes;
  return o;
}

void pacing() {
  const Compositor all[] = {
      {"3 ms before, 60 Hz", 60, 3e-3, 0},
      {"3 ms before, 144 Hz", 144, 3e-3, 0},
      {"2 ms before, 240 Hz", 240, 2e-3, 0},
      {"7 ms before, 60 Hz (Weston)", 60, 7e-3, 0},
      {"right after the refresh before, 60 Hz (Sway)", 60, 1 / 60. - 0.2e-3, 0},
      {"a refresh and a bit before, 144 Hz", 144, 1 / 144. + 0.5e-3, 0},
      {"3 to 3.6 ms before, 60 Hz", 60, 3e-3, 0.6e-3},
      {"2 ms before, later 6, 60 Hz", 60, 2e-3, 0, 6e-3, 2},
      {"9 ms before, later 2, 60 Hz", 60, 9e-3, 0, 2e-3, 20},
      {"3 ms before, 60 Hz, a busy machine", 60, 3e-3, 0, 0, 0, 0.2},
  };
  for (const Compositor &k : all) {
    const Outcome o = run(k);
    std::printf("  %-46s %5.1f %% of the refreshes new, %.2f %% of presents late, begun %.2f ms sooner than needed\n",
                k.what, o.fresh * 100, o.missed * 100, o.spare);
    CHECK(o.fresh > (k.busy > 0 ? 0.8 : 0.99), "%s: only %.1f %% of the refreshes show something new", k.what,
          o.fresh * 100);
    CHECK(o.missed < (k.busy > 0 ? 0.2 : 0.01), "%s: %.2f %% of the presents come too late", k.what, o.missed * 100);
    CHECK(o.spare < (k.busy > 0 ? 4 : 1.2), "%s: begun %.2f ms sooner than needed", k.what, o.spare);
  }

  FramePacer p;
  CHECK(p.due(100) == 0, "nothing is known yet: now");
  p.presented(1, 100);
  p.shown(1, 100.02, 1 / 60.);
  CHECK(p.due(100.021) > 100.021, "once a refresh is known, the time before the next one");
  CHECK(p.due(102) == 0, "the refreshes are long ago: now");
  p.shown(2, 102, 0);
  CHECK(p.due(102.001) == 0, "the refreshes follow the content (VRR): now");
}

// ---- buffers that go round ----
// A window of numbers: every place holds the number of the present that changed it last.
void history() {
  constexpr int w = 37, h = 29;
  using Window = std::vector<int>;
  const auto fill = [](Window &to, const RectI &r, auto &&what) {
    for (int y = r.y0; y < r.y1; y++)
      for (int x = r.x0; x < r.x1; x++) to[y * w + x] = what(y * w + x);
  };
  PartsHistory history;
  Window truth(w * h, 0);
  struct Buffer {
    Window px = Window(w * h, -1);
    int presented = 0;  // the number of the present it was last in (0: none)
  };
  std::vector<Buffer> buffers(4);
  int64_t drawn = 0, changed = 0;
  for (int k = 1; k <= 3000; k++) {
    if (k % 400 == 0) {  // a resize: new buffers
      history.forget();
      for (Buffer &b : buffers) b = {};
    }
    Parts fresh;
    fresh.all = k % 97 == 0;
    // now and then more parts than are kept one by one
    for (int i = k % 50 ? upto(4) : 60; i > 0; i--) {
      const int x = upto(w), y = upto(h);
      fresh.add(RectI{x, y, x + 1 + upto(12), y + 1 + upto(5)}.cut({0, 0, w, h}));
    }
    const RectI all{0, 0, w, h};
    if (fresh.all) fill(truth, all, [k](int) { return k; });
    else
      for (int i = 0; i < fresh.n; i++) fill(truth, fresh.r[i], [k](int) { return k; });

    // EGL gives any that is free: mostly by turns, sometimes one again at once, sometimes one that was long away
    Buffer &b = buffers[upto(5) ? k % 3 : upto(4)];
    const int age = b.presented ? k - b.presented : 0;
    const Parts todo = history.to_draw(fresh, age);
    if (todo.all) fill(b.px, all, [&](int i) { return truth[i]; });
    else
      for (int i = 0; i < todo.n; i++) fill(b.px, todo.r[i], [&](int i) { return truth[i]; });
    b.presented = k;
    for (int i = 0; i < todo.n && !todo.all; i++) drawn += todo.r[i].width() * todo.r[i].height();
    for (int i = 0; i < fresh.n && !todo.all; i++) changed += fresh.r[i].width() * fresh.r[i].height();
    if (b.px != truth) {
      CHECK(false, "present %d into a buffer %d presents old: not what is to be shown", k, age);
      return;
    }
  }
  CHECK(drawn < 6 * changed, "far more is drawn than has changed: %lld for %lld", static_cast<long long>(drawn),
        static_cast<long long>(changed));
}

// ---- a window of an X server ----
struct Image {
  int width, height;
  std::vector<uint8_t> px;
  Image(int w, int h) : width(w), height(h), px(size_t(w) * h * 4) {}
  Pixels ref() const { return {px.data(), width, height}; }
};

// What is on the window now against the reference. The server may still be at it: some tries.
bool on_window(::Display *x, Window window, const std::vector<uint8_t> &want, int w, int h, int &off) {
  for (int k = 0; k < 40; k++) {
    XSync(x, False);
    XImage *i = XGetImage(x, window, 0, 0, w, h, AllPlanes, ZPixmap);
    if (!i) return false;
    off = 0;
    for (int py = 0; py < h; py++)
      for (int px = 0; px < w; px++) {
        const unsigned long v = XGetPixel(i, px, py);
        const uint8_t *r = &want[(size_t(py) * w + px) * 4];
        const int got[3] = {int(v >> 16 & 255), int(v >> 8 & 255), int(v & 255)};
        for (int c = 0; c < 3; c++) off = std::max(off, std::abs(got[c] - r[c]));
      }
    XDestroyImage(i);
    if (off <= 2) return true;
    timespec t{0, 10'000'000};
    nanosleep(&t, nullptr);
  }
  return false;
}

void x11_window() {
  ::Display *x = XOpenDisplay(nullptr);
  if (!x) {
    std::printf("no X server here: the window is not tested\n");
    return;
  }
  int w = 320, h = 200;
  XSetWindowAttributes a{};
  a.override_redirect = True;  // no window manager's frame, place or size
  const Window window = XCreateWindow(x, DefaultRootWindow(x), 20, 20, w, h, 0, CopyFromParent, InputOutput, nullptr,
                                      CWOverrideRedirect, &a);
  XMapRaised(x, window);
  XSync(x, False);

  NativeWindow n;
  n.kind = NativeWindow::Kind::X11;
  n.window = reinterpret_cast<void *>(static_cast<uintptr_t>(window));
  n.display = x;
  std::string why;
  auto d = make_display(n, w, h, false, why);
  CHECK(d, "X11: no display: %s", why.c_str());
  if (d) {
    Image picture(96, 64), ui(w, h);
    const auto paint = [&](int y0, int y1) {
      for (int y = y0; y < y1; y++)
        for (int i = 0; i < picture.width * 4; i++) picture.px[size_t(y) * picture.width * 4 + i] = uint8_t(upto(256));
    };
    const auto place = [&](const RectI &r) {
      for (int y = r.y0; y < r.y1; y++)
        for (int i = r.x0; i < r.x1; i++) {
          uint8_t *p = &ui.px[(size_t(y) * ui.width + i) * 4];
          p[3] = uint8_t(upto(4) * 85);
          for (int c = 0; c < 3; c++) p[c] = uint8_t(upto(256) * p[3] / 255);
        }
    };
    Composition c{w, h, {40, 0, 280, 187}, {}, {40, 0, 280, 200}, 1, 1, true};
    paint(0, 64);
    place({0, 0, 40, h});
    d->picture(picture.px.data(), 96, 64, 0, 64);
    d->ui(ui.px.data(), w, h, size_t(w) * 4, nullptr, -1);
    bool whole = true;
    int seen = 0;
    for (int k = 0; k < 120; k++) {
      if (k == 60) {
        w = 280, h = 230;
        XResizeWindow(x, window, w, h);
        XSync(x, False);
        d->resize(w, h);
        c.width = w, c.height = h, c.clip = {40, 0, 240, 230};
        ui = Image(w, h);
        place({0, 0, 40, h});
        d->ui(ui.px.data(), w, h, size_t(w) * 4, nullptr, -1);
        whole = true;
      }
      const int y0 = upto(60), y1 = y0 + 4;
      paint(y0, y1);
      d->picture(picture.px.data(), 96, 64, y0, y1);
      const int px = upto(30), py = upto(h - 20);
      const float line = c.picture.h / 64;
      const RectI changed[] = {{40, int((y0 - 2) * line), w, int(std::ceil((y1 + 2) * line))},
                               {px, py, px + 10, py + 12}};
      place(changed[1]);
      d->ui(ui.px.data(), w, h, size_t(w) * 4, &changed[1], 1);
      CHECK(d->wait_room(1000), "X11: no room for present %d", k);
      const auto p = d->present(c, whole ? nullptr : changed, whole ? -1 : 2);
      CHECK(p.result == kp::desk::Display::Presented::Result::Ok, "X11: present %d", k);
      whole = false;
      if (k % 10 != 9 && k != 61) continue;
      std::vector<uint8_t> want;
      compose_reference(c, picture.ref(), {}, {}, ui.ref(), want);
      int off = 0;
      seen++;
      if (!on_window(x, window, want, w, h, off)) {
        CHECK(false, "X11: %d levels off on the window after present %d", off, k);
        break;
      }
    }
    std::printf("X11: %d looks at the window, each as it should be; %.2f Hz\n", seen, d->refresh_hz());

    // the window goes before the display does (a crash of the toolkit's, or its mistake): no more than a failed present
    XDestroyWindow(x, window);
    XSync(x, False);
    for (int k = 0; k < 5; k++) d->wait_room(20), d->present(c, nullptr, -1);
  }
  d.reset();
  XCloseDisplay(x);
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  pacing();
  history();
  x11_window();
  std::printf(failures ? "%d failed\n" : "all well\n", failures);
  return failures ? 1 : 0;
}
#endif
