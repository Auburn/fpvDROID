// How this system's Display (display/display.h) does on a real window: a moving picture is handed to it a strip at a
// time, as the decoder does, in a window, through resizes, a hide and a show, in full screen and back. Once a second it
// says how many presents went up, by which way, and how long after they were handed over they were on the screen.
//
//   present_test [--vsync] [--seconds N] [--lines N] [--x11 | --wayland]
//     --seconds  for each of the parts (3)      --lines  of the picture in a strip, of 480 (32: the phones'; 8)
//
// On Linux the window manager decides: run it on KWin, Mutter, Sway and an X11 desktop. WSLg runs it too, but its
// compositor sends the window over RDP: that shows that the code works and says nothing of the delay.
#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "display/display.h"

using namespace kp::desk;

namespace {

constexpr int kWidth = 720, kHeight = 480;  // the picture
constexpr double kPicturesASecond = 60;

double now_s() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

std::atomic<int> failures{0};
void failed(const std::string &what) {
  std::printf("FAILED: %s\n", what.c_str());
  failures++;
}

const char *words(Display::Path p) {
  return p == Display::Path::Direct ? "direct" : p == Display::Path::Composited ? "composited" : "way not known";
}

NativeWindow handles(SDL_Window *w) {
  const SDL_PropertiesID p = SDL_GetWindowProperties(w);
  const auto pointer = [&](const char *name) { return SDL_GetPointerProperty(p, name, nullptr); };
  NativeWindow n;
  if (void *hwnd = pointer(SDL_PROP_WINDOW_WIN32_HWND_POINTER)) {
    n = {NativeWindow::Kind::Win32, hwnd, nullptr};
  } else if (void *surface = pointer(SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER)) {
    n = {NativeWindow::Kind::Wayland, surface, pointer(SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER)};
  } else if (const Sint64 window = SDL_GetNumberProperty(p, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0)) {
    n = {NativeWindow::Kind::X11, reinterpret_cast<void *>(static_cast<uintptr_t>(window)),
         pointer(SDL_PROP_WINDOW_X11_DISPLAY_POINTER)};
  }
  return n;
}

// The thread that draws, on one window from its making to its end.
class Drawer {
public:
  Drawer(SDL_Window *w, bool vsync, int lines) : _native(handles(w)), _vsync(vsync), _lines(lines) {
    size(w);
    _thread = std::thread([this] { loop(); });
  }
  ~Drawer() {
    _stop = true;
    _thread.join();
  }
  void size(SDL_Window *w) {  // main thread
    int width = 0, height = 0;
    SDL_GetWindowSizeInPixels(w, &width, &height);
    _size = uint64_t(uint32_t(width)) << 32 | uint32_t(height);
    _all = true;
  }

private:
  struct Second {
    double from = 0;
    int presents = 0, skipped = 0, no_room = 0, dropped = 0, unknown = 0;
    std::vector<double> took, shown;  // ms: the call; handed over -> on the screen
  };

  void loop() {
    std::string why;
    int w = int(_size >> 32), h = int(_size & 0xffffffff);
    auto d = make_display(_native, w, h, _vsync, why);
    if (!d) return failed("no display: " + why);
    std::vector<uint8_t> px(size_t(kWidth) * kHeight * 4);
    paint(px, 0, kHeight, 0);
    d->picture(px.data(), kWidth, kHeight, 0, kHeight);

    const double strip_s = 1 / kPicturesASecond * _lines / kHeight, begun = now_s();
    Second s;
    s.from = begun;
    struct Handed {
      uint64_t id;
      double t;
    };
    std::vector<Handed> handed;
    int64_t done = 0;  // strips
    bool all = true;
    Composition c;
    while (!_stop) {
      // the strips that have come by now: with none, the time of the next
      const auto come = static_cast<int64_t>((now_s() - begun) / strip_s);
      if (come <= done) {
        std::this_thread::sleep_for(std::chrono::duration<double>(begun + (double(done) + 1) * strip_s - now_s()));
        continue;
      }
      if (const double due = d->due(now_s()); due > now_s())
        std::this_thread::sleep_for(std::chrono::duration<double>(due - now_s()));
      if (!d->wait_room(100)) {
        s.no_room++;
        continue;
      }
      const uint64_t size = _size;
      if (int(size >> 32) != w || int(size & 0xffffffff) != h) {
        w = int(size >> 32), h = int(size & 0xffffffff);
        if (!d->resize(w, h)) return failed("resize");
      }
      all = _all.exchange(false) || all;
      c.width = w, c.height = h;
      c.clip = {0, 0, float(w), float(h)};
      c.picture = layout(c.clip, 4.f / 3, Fit::Fit, 1);
      c.gain = 1;
      std::vector<RectI> changed;
      const auto until = static_cast<int64_t>((now_s() - begun) / strip_s);
      if (until - done >= kHeight / _lines) done = until - kHeight / _lines, all = true;  // more than a picture of them
      for (; done < until; done++) {
        const int y0 = int(done * _lines % kHeight), y1 = std::min(y0 + _lines, kHeight);
        paint(px, y0, y1, done * _lines / kHeight);
        d->picture(px.data(), kWidth, kHeight, y0, y1);
        const float line = c.picture.h / kHeight;
        changed.push_back({0, int(std::floor(c.picture.y + float(y0 - 2) * line)), w,
                           int(std::ceil(c.picture.y + float(y1 + 2) * line))});
      }
      const double t0 = now_s();
      const Display::Presented p = d->present(c, all ? nullptr : changed.data(), all ? -1 : int(changed.size()));
      s.took.push_back((now_s() - t0) * 1e3);
      if (p.result == Display::Presented::Result::Lost) return failed("the display was lost");
      all = p.result == Display::Presented::Result::Skipped;
      all ? s.skipped++ : s.presents++;
      if (p.id && !all) handed.push_back({p.id, p.t});
      while (!handed.empty()) {
        const int64_t at = d->shown_at(handed[0].id);
        if (at == -2 && now_s() - handed[0].t < 0.5) break;  // not yet (latency.h kPending)
        if (at > 0) s.shown.push_back((double(at) * 1e-9 - handed[0].t) * 1e3);
        else at == -1 ? s.dropped++ : s.unknown++;
        handed.erase(handed.begin());
      }
      if (now_s() - s.from >= 1) say(s, *d, w, h), s = {}, s.from = now_s();
    }
  }

  static void say(Second &s, Display &d, int w, int h) {
    const auto at = [](std::vector<double> &v, double part) {
      if (v.empty()) return 0.;
      std::sort(v.begin(), v.end());
      return v[size_t(part * double(v.size() - 1))];
    };
    std::printf("  %4d x %4d  %4d presents  %-13s %7.2f Hz  a present %.2f ms (95 %%: %.2f)", w, h, s.presents,
                words(d.path()), d.refresh_hz(), at(s.took, 0.5), at(s.took, 0.95));
    if (d.gives_shown_times())
      std::printf("  shown after %.1f ms (95 %%: %.1f), %zu; dropped %d, not known %d", at(s.shown, 0.5),
                  at(s.shown, 0.95), s.shown.size(), s.dropped, s.unknown);
    if (s.skipped) std::printf("  skipped %d", s.skipped);
    if (s.no_room) std::printf("  no room %d times", s.no_room);
    std::printf("\n");
  }

  // Lines [y0, y1) of picture `n`: bars that move, so that a line left behind is seen.
  static void paint(std::vector<uint8_t> &px, int y0, int y1, int64_t n) {
    for (int y = y0; y < y1; y++)
      for (int x = 0; x < kWidth; x++) {
        uint8_t *p = &px[(size_t(y) * kWidth + x) * 4];
        const bool bar = (x + n * 4) % 120 < 24;
        p[0] = bar ? 255 : uint8_t(x * 200 / kWidth);
        p[1] = bar ? 255 : uint8_t(y * 200 / kHeight);
        p[2] = bar ? 255 : 90;
        p[3] = 255;
      }
  }

  const NativeWindow _native;
  const bool _vsync;
  const int _lines;
  std::atomic<uint64_t> _size{0};
  std::atomic<bool> _all{true}, _stop{false};
  std::thread _thread;
};

}  // namespace

int main(int argc, char **argv) {
  bool vsync = false;
  int seconds = 3, lines = 32;
  for (int i = 1; i < argc; i++) {
    const std::string a = argv[i];
    const int value = i + 1 < argc ? std::atoi(argv[i + 1]) : 0;
    if (a == "--vsync") vsync = true;
    else if (a == "--x11") SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "x11");
    else if (a == "--wayland") SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "wayland");
    else if (a == "--seconds" && value > 0) seconds = value, i++;
    else if (a == "--lines" && value > 0) lines = std::min(value, kHeight), i++;
    else return std::printf("what is %s?\n", a.c_str()), 2;
  }
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  if (!SDL_Init(SDL_INIT_VIDEO)) return std::printf("SDL: %s\n", SDL_GetError()), 77;
  std::printf("video driver %s, %d-line strips, Vsync %s\n", SDL_GetCurrentVideoDriver(), lines, vsync ? "on" : "off");
  SDL_Window *w = SDL_CreateWindow("present_test", 960, 600, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
  if (!w) return std::printf("no window: %s\n", SDL_GetError()), 77;

  std::unique_ptr<Drawer> drawer;
  bool closed = false;
  const auto run = [&](const char *what, double s) {
    if (closed) return;
    std::printf("%s\n", what);
    if (!drawer) drawer = std::make_unique<Drawer>(w, vsync, lines);
    for (const double end = now_s() + s; now_s() < end && !closed;) {
      SDL_Event e;
      if (!SDL_WaitEventTimeout(&e, 50)) continue;
      if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) closed = true;
      if (e.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED || e.type == SDL_EVENT_WINDOW_EXPOSED) drawer->size(w);
    }
  };
  // What changes the surface's role, or commits it, with nobody drawing (display/wayland_gles.h)
  const auto aside = [&](auto &&change) {
    drawer.reset();
    if (!change()) std::printf("  SDL: %s\n", SDL_GetError());
  };
  run("a window", seconds);
  for (int k = 0; k < 3 && !closed; k++) {
    SDL_SetWindowSize(w, 700 + k * 90, 700 - k * 70);
    run("another size", 1.1);
  }
  aside([&] { return SDL_HideWindow(w); });
  aside([&] { return SDL_ShowWindow(w); });
  run("hidden and shown again", seconds);
  aside([&] { return SDL_SetWindowFullscreen(w, true) && SDL_HideCursor(); });
  run("full screen", seconds);
  if (!closed && !(SDL_GetWindowFlags(w) & SDL_WINDOW_FULLSCREEN)) std::printf("  (it was not made that)\n");
  aside([&] { return SDL_SetWindowFullscreen(w, false) && SDL_ShowCursor(); });
  run("a window again", seconds);
  drawer.reset();
  SDL_DestroyWindow(w);
  SDL_Quit();
  std::printf(failures ? "%d failed\n" : "no errors\n", failures.load());
  return failures ? 1 : 0;
}
