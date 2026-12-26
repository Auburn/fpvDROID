// The Linux Display on Wayland, against a compositor made here: one that takes a frame a refresh, or lets the picture
// tear, or says nothing for a while, as it is told to. What no machine this is built on can be relied on to have (a
// desktop, and one with tearing), and what goes wrong is a protocol error that ends the app, or a render thread that
// waits for ever. The buffers that EGL hands over are held against the reference on the way.
//
// Mesa draws into shared memory for it, on the CPU: no GPU and no desktop are needed.
#ifndef __linux__
int main() { return 77; }
#else
#include <sys/socket.h>
#include <time.h>
#include <wayland-client.h>
#include <wayland-server.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "display/display.h"
#include "presentation-time-server-protocol.h"
#include "tearing-control-v1-server-protocol.h"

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

double now_s() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// A thread of a machine with other work to do wakes later than it asked to: then too few presents are nobody's fault.
std::atomic<int> naps{0}, late_naps{0};
void nap(double s) {
  const double t = now_s();
  std::this_thread::sleep_for(std::chrono::duration<double>(s));
  naps++;
  if (now_s() - t > s + 1e-3) late_naps++;
}

constexpr double kRefresh = 1 / 60., kDeadline = 3e-3;

// ---- the compositor, on a thread of its own ----
class Compositor {
public:
  std::atomic<bool> tears{false};         // a commit that asks for it goes up at once
  std::atomic<bool> hidden{false};        // the window is not to be seen: no frame callback comes, and nothing is shown
  std::atomic<bool> still{false};         // it hears and says nothing ...
  std::atomic<bool> stands{false};        // ... from now on
  std::atomic<int> commits{0}, async_commits{0}, controls{0}, controls_made{0};

  explicit Compositor(bool tearing) {
    int fds[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds)) std::abort();
    _display = wl_display_create();
    wl_display_init_shm(_display);
    wl_global_create(_display, &wl_compositor_interface, 4, this, [](wl_client *c, void *me, uint32_t v, uint32_t id) {
      static const struct wl_compositor_interface calls = {.create_surface = create_surface,
                                                           .create_region = create_region};
      wl_resource_set_implementation(wl_resource_create(c, &wl_compositor_interface, int(v), id), &calls, me, nullptr);
    });
    const auto presentation = [](wl_client *c, void *me, uint32_t v, uint32_t id) {
      static const struct wp_presentation_interface calls = {.destroy = destroy, .feedback = feedback};
      wl_resource *r = wl_resource_create(c, &wp_presentation_interface, int(v), id);
      wl_resource_set_implementation(r, &calls, me, nullptr);
      wp_presentation_send_clock_id(r, CLOCK_MONOTONIC);
    };
    wl_global_create(_display, &wp_presentation_interface, 1, this, presentation);
    const auto manager = [](wl_client *c, void *me, uint32_t v, uint32_t id) {
      static const struct wp_tearing_control_manager_v1_interface calls = {.destroy = destroy,
                                                                           .get_tearing_control = get_tearing_control};
      wl_resource *r = wl_resource_create(c, &wp_tearing_control_manager_v1_interface, int(v), id);
      wl_resource_set_implementation(r, &calls, me, nullptr);
    };
    if (tearing) wl_global_create(_display, &wp_tearing_control_manager_v1_interface, 1, this, manager);
    _client = wl_client_create(_display, fds[0]);
    client = wl_display_connect_to_fd(fds[1]);
    _thread = std::thread([this] { loop(); });
  }
  ~Compositor() {
    _stop = true;
    _thread.join();
    wl_display_disconnect(client);
    if (_client) wl_client_destroy(_client);
    wl_display_destroy(_display);
  }

  wl_display *client;  // the other end of its connection
  void hang_up() { _hang_up = true; }

  // The buffer committed last, as R G B X.
  std::vector<uint8_t> last(int &width, int &height) {
    std::lock_guard l(_m);
    width = _width, height = _height;
    return _pixels;
  }

private:
  static void destroy(wl_client *, wl_resource *r) { wl_resource_destroy(r); }
  static Compositor *of(wl_resource *r) { return static_cast<Compositor *>(wl_resource_get_user_data(r)); }

  static void create_region(wl_client *c, wl_resource *, uint32_t id) {
    static const struct wl_region_interface calls = {.destroy = destroy,
                                                     .add = [](wl_client *, wl_resource *, int, int, int, int) {},
                                                     .subtract = [](wl_client *, wl_resource *, int, int, int, int) {}};
    wl_resource_set_implementation(wl_resource_create(c, &wl_region_interface, 1, id), &calls, nullptr, nullptr);
  }

  static void create_surface(wl_client *c, wl_resource *r, uint32_t id) {
    static const struct wl_surface_interface calls = {
        .destroy = destroy,
        .attach = [](wl_client *, wl_resource *r, wl_resource *buffer, int, int) { of(r)->_pending.buffer = buffer; },
        .damage = [](wl_client *, wl_resource *, int, int, int, int) {},
        .frame =
            [](wl_client *c, wl_resource *r, uint32_t id) {
              of(r)->_pending.frames.push_back(wl_resource_create(c, &wl_callback_interface, 1, id));
              wl_resource_set_implementation(of(r)->_pending.frames.back(), nullptr, of(r), forget);
            },
        .set_opaque_region = [](wl_client *, wl_resource *, wl_resource *) {},
        .set_input_region = [](wl_client *, wl_resource *, wl_resource *) {},
        .commit = [](wl_client *, wl_resource *r) { of(r)->commit(); },
        .set_buffer_transform = [](wl_client *, wl_resource *, int) {},
        .set_buffer_scale = [](wl_client *, wl_resource *, int) {},
        .damage_buffer = [](wl_client *, wl_resource *, int, int, int, int) {},
        .offset = [](wl_client *, wl_resource *, int, int) {},
    };
    wl_resource_set_implementation(wl_resource_create(c, &wl_surface_interface, wl_resource_get_version(r), id), &calls,
                                   of(r), nullptr);
  }

  static void get_tearing_control(wl_client *c, wl_resource *r, uint32_t id, wl_resource *) {
    Compositor *me = of(r);
    me->controls_made++;
    if (++me->controls > 1)
      return wl_resource_post_error(r, WP_TEARING_CONTROL_MANAGER_V1_ERROR_TEARING_CONTROL_EXISTS, "a second one");
    static const struct wp_tearing_control_v1_interface calls = {
        .set_presentation_hint = [](wl_client *, wl_resource *r, uint32_t hint) { of(r)->_async_next = hint == 1; },
        .destroy = destroy};
    wl_resource_set_implementation(wl_resource_create(c, &wp_tearing_control_v1_interface, 1, id), &calls, me,
                                   [](wl_resource *r) { of(r)->controls--, of(r)->_async_next = false; });
  }

  static void feedback(wl_client *c, wl_resource *r, wl_resource *, uint32_t id) {
    of(r)->_pending.feedback.push_back(wl_resource_create(c, &wp_presentation_feedback_interface, 1, id));
    wl_resource_set_implementation(of(r)->_pending.feedback.back(), nullptr, of(r), forget);
  }

  // The client may have destroyed what an answer was to go to.
  static void forget(wl_resource *gone) {
    for (Content *c : {&of(gone)->_pending, &of(gone)->_waiting})
      for (auto *list : {&c->frames, &c->feedback}) std::erase(*list, gone);
  }

  struct Content {
    wl_resource *buffer = nullptr;
    std::vector<wl_resource *> frames, feedback;
  };

  void commit() {
    commits++;
    _async = _async_next;
    if (_async) async_commits++;
    if (_pending.buffer) {
      if (wl_shm_buffer *b = wl_shm_buffer_get(_pending.buffer)) keep(b);
      // what waited is never shown: this takes its place
      for (wl_resource *f : std::exchange(_waiting.feedback, {})) answer(f, false, 0, 0);
      hold(std::exchange(_pending.buffer, nullptr));
    }
    auto &w = _waiting;
    w.frames.insert(w.frames.end(), _pending.frames.begin(), _pending.frames.end());
    w.feedback.insert(w.feedback.end(), _pending.feedback.begin(), _pending.feedback.end());
    _pending.frames.clear(), _pending.feedback.clear();
    if (_async && tears) show(now_s(), 0);
  }

  // The buffer on the screen is given back once another takes its place: EGL draws into those it has by turns.
  void hold(wl_resource *buffer) {
    if (_held.buffer && _held.buffer != buffer) {
      wl_list_remove(&_held.gone.link);
      wl_buffer_send_release(_held.buffer);
      _held.buffer = nullptr;
    }
    if (_held.buffer) return;
    _held.buffer = buffer;
    _held.gone.notify = [](wl_listener *l, void *) { reinterpret_cast<Held *>(l)->buffer = nullptr; };
    wl_resource_add_destroy_listener(buffer, &_held.gone);
  }

  void keep(wl_shm_buffer *b) {
    std::lock_guard l(_m);
    _width = wl_shm_buffer_get_width(b), _height = wl_shm_buffer_get_height(b);
    _pixels.resize(size_t(_width) * _height * 4);
    wl_shm_buffer_begin_access(b);
    for (int y = 0; y < _height; y++) {
      const auto *in = static_cast<const uint8_t *>(wl_shm_buffer_get_data(b)) + y * wl_shm_buffer_get_stride(b);
      uint8_t *out = &_pixels[size_t(y) * _width * 4];
      for (int x = 0; x < _width; x++, in += 4, out += 4) out[0] = in[2], out[1] = in[1], out[2] = in[0], out[3] = 255;
    }
    wl_shm_buffer_end_access(b);
  }

  static void answer(wl_resource *f, bool shown, double at, uint32_t flags) {
    const auto s = static_cast<uint64_t>(at);
    if (shown)
      wp_presentation_feedback_send_presented(f, uint32_t(s >> 32), uint32_t(s), uint32_t((at - double(s)) * 1e9),
                                              uint32_t(kRefresh * 1e9), 0, 0, flags);
    else
      wp_presentation_feedback_send_discarded(f);
    wl_resource_destroy(f);
  }

  void show(double at, uint32_t flags) {
    flags |= WP_PRESENTATION_FEEDBACK_KIND_HW_CLOCK;
    for (wl_resource *f : std::exchange(_waiting.feedback, {})) answer(f, true, at, flags);
    for (wl_resource *f : std::exchange(_waiting.frames, {})) {
      wl_callback_send_done(f, uint32_t(at * 1e3));
      wl_resource_destroy(f);
    }
  }

  void loop() {
    double refresh = now_s() + kRefresh;
    while (!_stop) {
      stands = still.load();
      if (stands) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        continue;
      }
      if (_hang_up.exchange(false)) wl_client_destroy(std::exchange(_client, nullptr));
      wl_event_loop_dispatch(wl_display_get_event_loop(_display), 1);
      const double now = now_s();
      if (now >= refresh - kDeadline) {  // it goes up with the refresh that comes
        naps++;
        if (now > refresh - kDeadline + 1.5e-3) late_naps++;
        if (!hidden) show(std::max(refresh, now), WP_PRESENTATION_FEEDBACK_KIND_VSYNC);
        while (refresh - kDeadline <= now) refresh += kRefresh;
      }
      wl_display_flush_clients(_display);
    }
  }

  wl_display *_display;
  wl_client *_client;
  Content _pending, _waiting;  // for the next commit; committed, not shown yet
  struct Held {
    wl_listener gone;  // (first: its address is this one's)
    wl_resource *buffer = nullptr;
  } _held;
  bool _async_next = false, _async = false;
  std::atomic<bool> _stop{false}, _hang_up{false};
  std::thread _thread;
  std::mutex _m;
  std::vector<uint8_t> _pixels;
  int _width = 0, _height = 0;
};

// ---- the app's side ----
struct Client {
  wl_display *display;
  wl_compositor *compositor = nullptr;
  wl_surface *surface = nullptr;

  explicit Client(wl_display *d) : display(d) {
    wl_registry *r = wl_display_get_registry(d);
    static const wl_registry_listener listener = {
        .global =
            [](void *me, wl_registry *r, uint32_t name, const char *what, uint32_t) {
              if (!std::strcmp(what, "wl_compositor"))
                static_cast<Client *>(me)->compositor =
                    static_cast<wl_compositor *>(wl_registry_bind(r, name, &wl_compositor_interface, 4));
            },
        .global_remove = [](void *, wl_registry *, uint32_t) {}};
    wl_registry_add_listener(r, &listener, this);
    wl_display_roundtrip(d);
    surface = wl_compositor_create_surface(compositor);
  }
  NativeWindow window() const { return {NativeWindow::Kind::Wayland, surface, display}; }
};

// A picture that comes in strips, and the display they go to as the screen hands them over.
struct Video {
  static constexpr int kW = 96, kH = 64, kStrip = 8;
  std::vector<uint8_t> px = std::vector<uint8_t>(size_t(kW) * kH * 4);
  Composition c;
  std::mt19937 rng{3};
  int next = 0;
  bool all = true;

  void size(int w, int h) {
    c = {w, h, {0, 5, float(w), float(h) - 9}, {}, {0, 0, float(w), float(h)}, 1, 1, false};
    all = true;
  }
  // Another strip, and all that waits for it presented, if there is room within `ms`.
  Display::Presented step(Display &d, int ms = 200) {
    for (int i = next * kW * 4; i < (next + kStrip) * kW * 4; i++) px[size_t(i)] = uint8_t(rng());
    d.picture(px.data(), kW, kH, next, next + kStrip);
    const float line = c.picture.h / kH;
    const RectI changed{0, int(std::floor(5 + float(next - 2) * line)), c.width,
                        int(std::ceil(5 + float(next + kStrip + 2) * line))};
    next = (next + kStrip) % kH;
    if (const double due = d.due(now_s()); due > now_s()) nap(due - now_s());
    if (!d.wait_room(ms)) return {.result = Display::Presented::Result::Skipped};
    const auto p = d.present(c, all ? nullptr : &changed, all ? -1 : 1);
    all = false;
    return p;
  }
};

using Result = Display::Presented::Result;

// The compositor's last buffer against the reference; it has to have come first.
void holds(Compositor &k, Display &d, const Video &v, const char *when) {
  CHECK(d.wait_room(500), "%s: the compositor does not take the present", when);
  int w = 0, h = 0;
  const std::vector<uint8_t> got = k.last(w, h);
  std::vector<uint8_t> want;
  compose_reference(v.c, {v.px.data(), Video::kW, Video::kH}, {}, {}, {}, want);
  CHECK(w == v.c.width && h == v.c.height, "%s: a buffer of %d x %d", when, w, h);
  if (got.size() != want.size()) return;
  int off = 0;
  for (size_t i = 0; i < got.size(); i++) off = std::max(off, std::abs(got[i] - want[i]));
  CHECK(off <= 2, "%s: the buffer is %d levels off the reference", when, off);
}

// Strips for `seconds`: how many presents went up a second.
struct Rate {
  double hz;
  bool busy;
};
Rate strips(Compositor &k, Display &d, Video &v, double seconds, const char *when) {
  const double t0 = now_s();
  const int before = k.commits;
  naps = late_naps = 0;
  for (int i = 0; now_s() - t0 < seconds; i++) {
    CHECK(v.step(d, 2000).result == Result::Ok, "%s: present %d", when, i);
    if (i % 20 == 19) holds(k, d, v, when);
    nap(1e-3);
  }
  return {(k.commits - before) / (now_s() - t0), late_naps * 50 > naps};
}
void judge(const char *what, const Rate &r, double least, double most) {
  std::printf("%s: %.0f presents a second%s\n", what, r.hz, r.busy ? " (a busy machine: too few are no failure)" : "");
  CHECK(r.hz < most && (r.hz > least || r.busy), "%s: %.0f presents a second, not %.0f to %.0f", what, r.hz, least,
        most);
}

int run() {
  Compositor k(true);
  Client app(k.client);
  Video v;
  v.size(160, 120);
  std::string why;
  auto d = make_display(app.window(), 160, 120, false, why);
  if (!d) {
    std::printf("no EGL for Wayland here: %s\n", why.c_str());
    return 77;
  }
  CHECK(d->gives_shown_times(), "wp_presentation is there, and not used");
  wl_display_roundtrip(app.display);
  CHECK(k.controls == 1, "%d tearing controls", k.controls.load());

  // through the compositor: one present a refresh, though strips come far more often
  strips(k, *d, v, 1, "composited");
  Rate rate = strips(k, *d, v, 1.5, "composited");
  judge("composited", rate, 52, 66);
  CHECK(k.async_commits == k.commits, "Vsync off: %d of %d commits ask to tear", k.async_commits.load(),
        k.commits.load());
  CHECK(d->path() == Display::Path::Composited, "composited: the way");
  CHECK(std::abs(d->refresh_hz() - 60) < 0.1, "composited: %.2f Hz", d->refresh_hz());
  int as_expected = 0;
  for (int i = 0; i < 30; i++) {
    const auto p = v.step(*d);
    nap(0.04);
    const double at = double(d->shown_at(p.id)) * 1e-9;  // (below 0: not known yet, or never shown)
    if (at < 0 && rate.busy) continue;
    // (p.t is taken once the commit is made: this thread held up in between, the compositor may have shown it by then)
    CHECK(at > p.t - 2e-3 && (at < p.t + 0.04 || rate.busy), "a present shown %.1f ms after it was handed over",
          (at - p.t) * 1e3);
    as_expected += std::abs(p.expected - (at + kRefresh / 2)) < 1e-3;
  }
  CHECK(as_expected >= 24 || rate.busy, "only %d of 30 presents were shown when they were expected", as_expected);

  // full screen, and the compositor lets it tear: every strip goes up
  k.tears = true;
  strips(k, *d, v, 0.3, "tearing");
  judge("tearing", strips(k, *d, v, 1, "tearing"), 150, 1e3);
  CHECK(d->due(now_s()) == 0, "tearing: still one a refresh");
  CHECK(d->path() == Display::Path::Direct, "tearing: the way");
  // ... and does not any more (the pointer is there, a notification)
  k.tears = false;
  strips(k, *d, v, 0.3, "tearing ended");
  CHECK(d->path() == Display::Path::Composited, "tearing ended: the way");

  // another size
  CHECK(d->resize(121, 77), "resize");
  v.size(121, 77);
  strips(k, *d, v, 0.5, "resized");

  // Vsync on: no commit asks to tear, and none goes up before the compositor wants it
  k.tears = true;
  d->set_vsync(true);
  v.step(*d);
  int before = k.async_commits;
  judge("Vsync on", strips(k, *d, v, 1, "Vsync on"), 45, 66);
  CHECK(k.async_commits == before, "Vsync on: commits ask to tear");
  k.hidden = true;  // no frame callback comes: the render thread has to have its say again within its time
  v.step(*d);
  double t0 = now_s();
  CHECK(!d->wait_room(50), "a window that is not to be seen has room for another present");
  CHECK(now_s() - t0 < 1, "a window that is not to be seen: waited %.0f ms for room, not 50", (now_s() - t0) * 1e3);
  k.hidden = false;
  CHECK(d->wait_room(200), "seen again: no room");
  d->set_vsync(false);

  // a compositor that stands still
  strips(k, *d, v, 0.2, "Vsync off again");
  d->wait_room(200);
  k.still = true;
  while (!k.stands) nap(1e-3);
  v.step(*d);
  t0 = now_s();
  CHECK(!d->wait_room(50), "a compositor that stands still has room for another present");
  CHECK(now_s() - t0 < 1, "a compositor that stands still: waited %.0f ms for room, not 50", (now_s() - t0) * 1e3);
  k.still = false;
  CHECK(d->wait_room(500), "it goes on: no room");

  // The window let go of and taken again, as for each change to full screen. The compositor would end the connection at
  // a second tearing control.
  for (int i = 0; i < 3; i++) {
    d.reset();
    wl_display_roundtrip(app.display);
    CHECK(k.controls == 0, "the tearing control stays when the display goes");
    d = make_display(app.window(), 121, 77, i % 2, why);
    CHECK(d, "a display again: %s", why.c_str());
    if (!d) return 1;
    v.next = 0, v.all = true;
    for (int n = 0; n < Video::kH / Video::kStrip; n++) v.step(*d);
    holds(k, *d, v, "a display again");
  }
  CHECK(wl_display_get_error(app.display) == 0, "the connection was ended by a protocol error");

  // and gone for good (with an answer still out; nobody presents where there is no room)
  k.still = true;
  while (!k.stands) nap(1e-3);
  v.step(*d);
  k.hang_up();
  k.still = false;
  Result last = Result::Ok;
  for (int i = 0; i < 50 && last != Result::Lost; i++) {
    nap(5e-3);
    if (d->wait_room(20)) last = d->present(v.c, nullptr, -1).result;
  }
  CHECK(last == Result::Lost, "the connection is gone, and the display does not say so");
  d.reset();
  return 0;
}

// A compositor without the protocol: nothing is asked of it, and nothing breaks
void no_tearing() {
  Compositor k(false);
  k.tears = true;
  Client app(k.client);
  Video v;
  v.size(100, 80);
  std::string why;
  auto d = make_display(app.window(), 100, 80, false, why);
  CHECK(d, "no tearing to be had: %s", why.c_str());
  if (!d) return;
  strips(k, *d, v, 0.5, "no tearing to be had");
  judge("no tearing to be had", strips(k, *d, v, 0.5, "no tearing to be had"), 45, 66);
  CHECK(k.controls_made == 0, "a tearing control of a compositor that has none");
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  setenv("LIBGL_ALWAYS_SOFTWARE", "1", 1);  // this compositor takes shared memory alone
  setenv("GALLIVM_PERF", "no_aos_sampling", 1);  // (exactly, not quickly)
  setenv("LP_NUM_THREADS", "0", 1);              // on this thread, not on one a core that all have to be waited for
  if (run() == 77) return 77;
  no_tearing();
  std::printf(failures ? "%d failed\n" : "all well\n", failures);
  return failures ? 1 : 0;
}
#endif
