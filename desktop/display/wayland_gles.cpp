// fpvDROID desktop, Linux: see wayland_gles.h.
#include "wayland_gles.h"

#include <poll.h>
#include <time.h>
#include <wayland-client.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>

#include "log.h"
#include "presentation-time-client-protocol.h"
#include "tearing-control-v1-client-protocol.h"

namespace kp::desk {

namespace {

// Answers that are still out: more would be asked of a compositor that gives none (a hidden window's).
constexpr size_t kMostFeedback = 64;

double seconds(clockid_t clock) {
  timespec t{};
  clock_gettime(clock, &t);
  return static_cast<double>(t.tv_sec) + t.tv_nsec * 1e-9;
}

template <class T>
T *on_queue(T *object, wl_event_queue *queue) {
  auto *wrapper = static_cast<T *>(wl_proxy_create_wrapper(object));
  if (wrapper) wl_proxy_set_queue(reinterpret_cast<wl_proxy *>(wrapper), queue);
  return wrapper;
}

}  // namespace

struct WaylandSide::Listeners {
  static void global(void *data, wl_registry *registry, uint32_t name, const char *interface, uint32_t version) {
    auto *s = static_cast<WaylandSide *>(data);
    const auto bind = [&](const wl_interface &i) {
      return wl_registry_bind(registry, name, &i, std::min(version, static_cast<uint32_t>(i.version)));
    };
    if (!std::strcmp(interface, wp_presentation_interface.name) && !s->_presentation) {
      s->_presentation = static_cast<wp_presentation *>(bind(wp_presentation_interface));
      static const wp_presentation_listener listener = {
          .clock_id = [](void *me, wp_presentation *, uint32_t c) { static_cast<WaylandSide *>(me)->_clock = c; }};
      wp_presentation_add_listener(s->_presentation, &listener, s);
    } else if (!std::strcmp(interface, wp_tearing_control_manager_v1_interface.name) && !s->_tearing_manager) {
      s->_tearing_manager = static_cast<wp_tearing_control_manager_v1 *>(bind(wp_tearing_control_manager_v1_interface));
    }
  }
  static void global_remove(void *, wl_registry *, uint32_t) {}

  // frame and sync callbacks: the slot that holds it is empty again
  static void done(void *data, wl_callback *callback, uint32_t) {
    *static_cast<wl_callback **>(data) = nullptr;
    wl_callback_destroy(callback);
  }

  static void sync_output(void *, struct wp_presentation_feedback *, wl_output *) {}
  static void presented(void *data, struct wp_presentation_feedback *, uint32_t sec_hi, uint32_t sec_lo, uint32_t nsec,
                        uint32_t refresh, uint32_t, uint32_t, uint32_t flags) {
    const Feedback f = answered(data);
    double at = static_cast<double>(uint64_t{sec_hi} << 32 | sec_lo) + nsec * 1e-9;
    if (f.side->_clock != CLOCK_MONOTONIC)  // (the steady clock's)
      at += seconds(CLOCK_MONOTONIC) - seconds(static_cast<clockid_t>(f.side->_clock));
    Shown s{.id = f.id, .ever = true, .at = at, .period = refresh * 1e-9};
    if (flags & WP_PRESENTATION_FEEDBACK_KIND_VARIABLE_RATE) s.period = 0;
    s.in_step = flags & WP_PRESENTATION_FEEDBACK_KIND_VSYNC;
    s.zero_copy = flags & WP_PRESENTATION_FEEDBACK_KIND_ZERO_COPY;
    f.side->_shown(s);
  }
  static void discarded(void *data, struct wp_presentation_feedback *) {
    const Feedback f = answered(data);
    f.side->_shown({.id = f.id, .ever = false});
  }
  static Feedback answered(void *data) {
    const Feedback f = *static_cast<Feedback *>(data);
    wp_presentation_feedback_destroy(f.object);
    f.side->_feedback.remove_if([data](const Feedback &o) { return &o == data; });
    return f;
  }
};

bool WaylandSide::open(wl_display *display, wl_surface *surface, bool tearing,
                       std::function<void(const Shown &)> shown) {
  close();
  _display = display;
  _shown = std::move(shown);
  _clock = CLOCK_MONOTONIC;
  _queue = wl_display_create_queue(display);
  if (_queue) {
    _display_here = on_queue(display, _queue);
    _surface_here = on_queue(surface, _queue);
  }
  if (!_display_here || !_surface_here) return false;
  _registry = wl_display_get_registry(_display_here);
  static const wl_registry_listener listener = {.global = Listeners::global, .global_remove = Listeners::global_remove};
  wl_registry_add_listener(_registry, &listener, this);
  // once for what there is, and once more for the clock
  if (wl_display_roundtrip_queue(display, _queue) < 0 || wl_display_roundtrip_queue(display, _queue) < 0) return false;
  if (tearing && _tearing_manager)
    _tearing = wp_tearing_control_manager_v1_get_tearing_control(_tearing_manager, _surface_here);
  return true;
}

void WaylandSide::close() {
  if (!_display) return;
  for (wl_callback **c : {&_frame, &_sync})
    if (*c) wl_callback_destroy(*c), *c = nullptr;
  for (const Feedback &f : _feedback) wp_presentation_feedback_destroy(f.object);
  _feedback.clear();
  if (_tearing) wp_tearing_control_v1_destroy(_tearing), _tearing = nullptr;
  if (_tearing_manager) wp_tearing_control_manager_v1_destroy(_tearing_manager), _tearing_manager = nullptr;
  if (_presentation) wp_presentation_destroy(_presentation), _presentation = nullptr;
  if (_registry) wl_registry_destroy(_registry), _registry = nullptr;
  if (_surface_here) wl_proxy_wrapper_destroy(_surface_here), _surface_here = nullptr;
  if (_display_here) wl_proxy_wrapper_destroy(_display_here), _display_here = nullptr;
  if (_queue) wl_event_queue_destroy(_queue), _queue = nullptr;
  wl_display_flush(_display);
  _display = nullptr;
}

void WaylandSide::set_async(bool on) {
  if (_tearing)
    wp_tearing_control_v1_set_presentation_hint(_tearing, on ? WP_TEARING_CONTROL_V1_PRESENTATION_HINT_ASYNC
                                                             : WP_TEARING_CONTROL_V1_PRESENTATION_HINT_VSYNC);
}

void WaylandSide::ask(wl_callback *&slot, wl_callback *callback) {
  if (slot) wl_callback_destroy(slot);
  slot = callback;
  static const wl_callback_listener listener = {.done = Listeners::done};
  if (callback) wl_callback_add_listener(callback, &listener, &slot);
}

void WaylandSide::before_commit(uint64_t id, bool frame) {
  if (_presentation && _feedback.size() < kMostFeedback) {
    _feedback.push_back({this, wp_presentation_feedback(_presentation, _surface_here), id});
    static const wp_presentation_feedback_listener listener = {.sync_output = Listeners::sync_output,
                                                               .presented = Listeners::presented,
                                                               .discarded = Listeners::discarded};
    wp_presentation_feedback_add_listener(_feedback.back().object, &listener, &_feedback.back());
  }
  if (frame) ask(_frame, wl_surface_frame(_surface_here));
}

void WaylandSide::after_commit() {
  ask(_sync, wl_display_sync(_display_here));
  wl_display_flush(_display);
}

bool WaylandSide::wait_taken(int timeout_ms) {
  return read(timeout_ms, [this] { return !_frame && !_sync; });
}

bool WaylandSide::broken() const { return wl_display_get_error(_display) != 0; }

// Until done(), or timeout_ms: what comes on the connection is read, and our own handlers are run. True: done.
bool WaylandSide::read(int timeout_ms, const std::function<bool()> &done) {
  using Clock = std::chrono::steady_clock;
  const auto until = Clock::now() + std::chrono::milliseconds(timeout_ms);
  wl_display_flush(_display);
  for (;;) {
    while (wl_display_prepare_read_queue(_display, _queue) != 0)
      if (wl_display_dispatch_queue_pending(_display, _queue) < 0) return false;
    // from here on wl_display_read_events() or wl_display_cancel_read(): SDL's thread waits for one of them
    if (done()) {
      wl_display_cancel_read(_display);
      return true;
    }
    const auto left = std::max(until - Clock::now(), Clock::duration::zero());
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(left).count();
    const timespec wait{static_cast<time_t>(ns / 1000000000), static_cast<long>(ns % 1000000000)};
    pollfd fd{wl_display_get_fd(_display), POLLIN, 0};
    const int n = ppoll(&fd, 1, &wait, nullptr);
    if (n > 0) {
      if (wl_display_read_events(_display) < 0) return false;
    } else {
      wl_display_cancel_read(_display);
      if (n < 0 && errno != EINTR) return false;
    }
    if (wl_display_dispatch_queue_pending(_display, _queue) < 0) return false;
    if (done()) return true;
    if (left == Clock::duration::zero()) return false;
  }
}

}  // namespace kp::desk
