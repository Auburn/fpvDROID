// The app in its window (shell/app_window.h), worked from outside as a user would: keys, a double click, full screen, a
// second start, the end. What came of each is read from the settings it keeps. There is no adapter. It puts a window on
// the screen for a few seconds, without taking the keyboard from anybody, and so only runs where that is asked for:
//
//   FPVDROID_WINDOW_TESTS=1 desk_app_window_tests           (else it is skipped)
//   ... desk_app_window_tests hang                          an adapter's driver that never answers: the process has to
//                                                           end by itself all the same, 10 s after the window has gone
#include <SDL3/SDL.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "checks.h"
#include "log.h"
#include "platform/platform.h"
#include "shell/app_window.h"
#include "shell/system_ports.h"
#include "ui/core.h"

using namespace kp::desk;

namespace {

double now_s() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
void wait(double s) { std::this_thread::sleep_for(std::chrono::duration<double>(s)); }

bool wait_for(const std::function<bool()> &there, double seconds = 10) {
  for (const double end = now_s() + seconds; !there(); wait(0.02))
    if (now_s() > end) return false;
  return true;
}

// On the window's thread, as SDL asks of nearly all its calls; back when it is done, or when that thread takes none any
// more (the app has ended before its time).
void on_main(std::function<void()> what) {
  struct Job {
    std::function<void()> what;
    std::promise<void> done;
  };
  auto *const job = new Job{std::move(what), {}};
  const auto done = job->done.get_future();
  SDL_RunOnMainThread(
      [](void *me) {
        const std::unique_ptr<Job> j(static_cast<Job *>(me));
        j->what();
        j->done.set_value();
      },
      job, false);
  CHECK(done.wait_for(std::chrono::seconds(20)) == std::future_status::ready);
}

SDL_Window *window() {
  int n = 0;
  SDL_Window **all = SDL_GetWindows(&n), *w = n ? all[0] : nullptr;
  SDL_free(all);
  return w;
}

void key(SDL_Keycode k, SDL_Keymod mod = SDL_KMOD_NONE) {
  on_main([=] {
    SDL_Event e{};
    e.key.windowID = SDL_GetWindowID(window());
    e.key.key = k;
    e.key.mod = mod;
    for (const bool down : {true, false}) {
      e.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
      e.key.down = down;
      SDL_PushEvent(&e);
    }
  });
}

// (x, y: in the desktop's units, as SDL's events are)
void click(float x, float y, int times) {
  for (int i = 0; i < 2 * times; i++) {
    on_main([=] {
      SDL_Event e{};
      e.button.windowID = SDL_GetWindowID(window());
      e.button.button = SDL_BUTTON_LEFT;
      e.button.x = x, e.button.y = y;
      e.type = i % 2 ? SDL_EVENT_MOUSE_BUTTON_UP : SDL_EVENT_MOUSE_BUTTON_DOWN;
      e.button.down = i % 2 == 0;
      e.button.clicks = Uint8(1 + i / 2);
      SDL_PushEvent(&e);
    });
    wait(0.06);  // (as a hand has it: what the first click does is there before the second)
  }
}

void move(float x, float y) {
  on_main([=] {
    SDL_Event e{};
    e.type = SDL_EVENT_MOUSE_MOTION;
    e.motion.windowID = SDL_GetWindowID(window());
    e.motion.x = x, e.motion.y = y;
    SDL_PushEvent(&e);
  });
}

// ---- the menu's controls, by their names: those of its last frame ----
std::vector<Core::Control> g_controls;  // the window's thread
std::vector<Core::Control> g_seen;
std::mutex g_seen_m;
void look(const Turn &) {
  if (core().controls != &g_controls) core().controls = &g_controls, core().next = 0;
  const std::lock_guard l(g_seen_m);
  g_seen = g_controls;
}

void click(const std::string &control, int times) {
  Core::Control at;
  const bool there = wait_for([&] {
    const std::lock_guard l(g_seen_m);
    for (const Core::Control &c : g_seen)
      if (c.id == control) return at = c, true;
    return false;
  }, 3);
  CHECK(there || (std::fprintf(stderr, "  there is no \"%s\"\n", control.c_str()), false));
  if (!there) return;
  float density = 1;
  on_main([&] { density = SDL_GetWindowPixelDensity(window()); });
  click((at.x + at.w / 2) / density, (at.y + at.h / 2) / density, times);
}

bool full_screen() {
  bool full = false;
  on_main([&] { full = SDL_GetWindowFlags(window()) & SDL_WINDOW_FULLSCREEN; });
  return full;
}

// On Wayland SDL tells the compositor of a new size, and a moment later that it is the answer to another state of the
// window. That moment made long here: with the picture going up meanwhile, the compositor ends the connection, and the
// app with it, if it looks at that as WSLg's does.
void wayland_takes_its_time() {
  on_main([] {
    SDL_AddEventWatch(
        [](void *, SDL_Event *e) {
          if (e->type == SDL_EVENT_WINDOW_RESIZED) wait(0.05);
          return true;
        },
        nullptr);
  });
}

#if defined(__APPLE__)
constexpr SDL_Keymod kHeld = SDL_KMOD_LGUI;
#else
constexpr SDL_Keymod kHeld = SDL_KMOD_LCTRL;
#endif

// What a user does. s: the running app's settings
void use(SettingsStore &s, const std::string &name) {
  const auto is = [&](const std::function<bool(const Settings &)> &so) {
    return wait_for([&] { return so(s.get()); });
  };
  const bool there = wait_for([] { return window() && !(SDL_GetWindowFlags(window()) & SDL_WINDOW_HIDDEN); });
  CHECK(there);
  if (!there) return;
  wait(0.5);

  // a channel by its name; not by half of one, nor with the 2 s between gone by
  key(SDLK_R), key(SDLK_5);
  CHECK(is([](const Settings &x) { return x.channel_mhz == 5806 && x.band == 'R'; }));
  key(SDLK_F), key(SDLK_ESCAPE), key(SDLK_1);
  key(SDLK_A), key(SDLK_KP_2);
  CHECK(is([](const Settings &x) { return x.channel_mhz == 5845; }));
  std::string title;
  CHECK(wait_for([&] {
    on_main([&] { title = SDL_GetWindowTitle(window()); });
    return title == "fpvDROID · A2";
  }));

  // the menu: M hides it and shows it, Esc shows it and never hides it
  CHECK(s.get().menu_open);
  key(SDLK_ESCAPE), wait(0.3);
  CHECK(s.get().menu_open);
  key(SDLK_M, kHeld), wait(0.3);  // (a Mac makes the window small with it)
  CHECK(s.get().menu_open);
  key(SDLK_M);
  CHECK(is([](const Settings &x) { return !x.menu_open; }));
  key(SDLK_ESCAPE);
  CHECK(is([](const Settings &x) { return x.menu_open; }));
  key(SDLK_3, kHeld);
  CHECK(is([](const Settings &x) { return x.tab == int(Tab::View); }));
  key(SDLK_M), key(SDLK_6, kHeld);  // (a tab opens it)
  CHECK(is([](const Settings &x) { return x.tab == int(Tab::Dvr) && x.menu_open; }));
  const InfoDetail info = s.get().info_detail;
  key(SDLK_I);
  CHECK(is([&](const Settings &x) { return x.info_detail != info; }));

  // full screen and back: the window is where and as large as it was
  int w = 0, h = 0, x = 0, y = 0;
  bool knows_where = true;
  on_main([&] {
    knows_where = SDL_GetCurrentVideoDriver() != std::string("wayland");  // (there no window is told where it is)
    SDL_SetWindowPosition(window(), 140, 130);
    SDL_SetWindowSize(window(), 1010, 640);
    SDL_SyncWindow(window());
  });
  wait(0.6);
  on_main([&] { SDL_GetWindowSize(window(), &w, &h), SDL_GetWindowPosition(window(), &x, &y); });
  CHECK(is([&](const Settings &k) {
    return k.window_w == w && k.window_h == h && (!knows_where || (k.window_x == x && k.window_y == y));
  }));
  // (with a moment between there and back, as a hand has it: WSLg's compositor loses the way back 25 ms after the way
  // there)
  const auto rest = [] { wait(0.4); };
  key(SDLK_F11);
  CHECK(is([](const Settings &k) { return k.fullscreen; }) && full_screen());
  rest(), key(SDLK_ESCAPE);
  CHECK(is([](const Settings &k) { return !k.fullscreen; }) && !full_screen());
  rest(), click(float(w) - 100, float(h) / 2, 2);
  CHECK(is([](const Settings &k) { return k.fullscreen; }));
  rest(), key(SDLK_F11);
  CHECK(is([](const Settings &k) { return !k.fullscreen; }));
  wait(0.6);
  click(200, float(h) - 60, 2);  // on the menu: nothing of the window's
  wait(0.5);
  CHECK(!full_screen());
  // ... nor where a button of the menu's has the first click, and has gone from under the second
  click("hide menu", 2);
  wait(0.5);
  CHECK(!s.get().menu_open && !full_screen());
  // One click on it, and the mouse left alone: the arrow goes from the picture that is under it now
  key(SDLK_M), wait(0.6);
  click("hide menu", 1);
  CHECK(is([](const Settings &k) { return !k.menu_open; }));
  CHECK(wait_for([] {
    bool arrow = true;
    on_main([&] { arrow = SDL_CursorVisible(); });
    return !arrow;
  }, 5));
  move(float(w) / 2, float(h) / 2);  // (the buttons over the picture come)
  click("menu", 2);
  wait(0.5);
  CHECK(s.get().menu_open && !full_screen());
  key(SDLK_M), wait(0.3), move(float(w) / 2 + 9, float(h) / 2);
  click("full screen", 2);  // (there, and not back with the second click; macOS takes most of a second to go there)
  CHECK(is([](const Settings &k) { return k.fullscreen; }));
  wait(1);
  CHECK(s.get().fullscreen && full_screen());
  key(SDLK_F11), key(SDLK_M);
  CHECK(is([](const Settings &k) { return !k.fullscreen && k.menu_open; }));
  wait(0.6);

  if (!knows_where) wayland_takes_its_time();
  on_main([] { SDL_MaximizeWindow(window()); });
  CHECK(is([](const Settings &k) { return k.maximized; }));
  rest(), key(SDLK_F11);
  CHECK(is([](const Settings &k) { return k.fullscreen && k.maximized; }));
  rest(), key(SDLK_F11);
  CHECK(is([](const Settings &k) { return !k.fullscreen && k.maximized; }));
  on_main([] { SDL_RestoreWindow(window()); });
  CHECK(is([](const Settings &k) { return !k.maximized; }));
  wait(0.6);
  const Settings after = s.get();
  SAME(after.window_w, w);
  SAME(after.window_h, h);
  SAME(after.window_x, knows_where ? x : -1);
  SAME(after.window_y, knows_where ? y : -1);

  // a second start finds this one (which is asked to come to the front, and goes on)
  std::thread([&] { CHECK(!OneApp(name).first()); }).join();
  wait(0.5);
  key(SDLK_Q, kHeld);
}

}  // namespace

int main(int argc, char **argv) {
  const bool hang = argc > 1 && std::string(argv[1]) == "hang";
  if (!hang && !std::getenv("FPVDROID_WINDOW_TESTS")) {
    std::printf("FPVDROID_WINDOW_TESTS is not set: no window is opened\n");
    return 77;
  }
  if (!std::getenv("KP_TEST_VERBOSE")) kp::set_log_sink([](kp::LogLevel, const char *) {});
  const std::string file = (std::filesystem::temp_directory_path() / "fpvdroid_window_test.json").string();
  std::error_code ec;
  std::filesystem::remove(file, ec);
  const auto settings = std::make_shared<SettingsStore>(file);
  SystemPorts system = simulated_ports();
  system.list_adapters = [hang] {
    if (hang) wait(1000);
    return std::vector<Adapter>();
  };
  system.keep_screen_on = [](bool) {};
  Command c;
  c.width = 900, c.height = 620;
  c.test_card = true;  // (something goes up at every refresh, whatever happens to the window)
  c.quit_after = hang ? 2 : 90;  // (whatever comes)

  const std::string name = "fpvdroid_app_window_test";
  OneApp one(name);
  CHECK(one.first());
  if (hang) {
    std::printf("the window goes after 2 s, the process after 10 more, with exit code 1\n");
    run_app(c, settings, system, one);
    std::printf("... it did not\n");
    return 2;
  }
  std::thread user([&] { use(*settings, name); });
  const double t0 = now_s();
  const std::string why = run_app(c, settings, system, one, look);
  CHECK(now_s() - t0 < 85);
  user.join();
  SAME(why, "");
  const Settings kept = settings->get();
  CHECK(kept.channel_mhz == 5845 && kept.window_w > 0 && kept.tab == int(Tab::Dvr));
  std::filesystem::remove(file, ec);
  return done("app_window_tests");
}
