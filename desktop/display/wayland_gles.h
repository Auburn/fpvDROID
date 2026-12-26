// fpvDROID desktop, Linux: what the display asks of the Wayland compositor itself, beside what EGL does: whether the
// picture may tear (wp_tearing_control_v1), when each present was on the screen and how it got there (wp_presentation),
// and when the compositor has taken the last one.
//
// The window is SDL's, and so are its surface and the connection. All that is made here is on an event queue of its
// own: the render thread runs no handler of SDL's, and SDL's thread none of these. Either may read the connection for
// both.
//
// What the main thread does to the surface meanwhile goes into the next commit, whoever makes it: SDL's viewport (the
// buffer is as large as the window in pixels, the viewport says how large that is on the desktop), opaque region and
// ack_configure are meant to go with ours. What must not happen while we commit is the surface losing or getting its
// role (a protocol error, which ends the connection and the app with it), or a commit of SDL's between the parts of
// EGL's with explicit sync (the same). So the window's owner
// - attaches (Screen::attach) once the window is shown (SDL_EVENT_WINDOW_SHOWN), not before;
// - detaches before SDL_HideWindow and SDL_DestroyWindow, and attaches again after SDL_ShowWindow;
// - detaches around SDL_SetWindowFullscreen and SDL_MaximizeWindow, which commit (the picture stays as it was until the
//   next present after them; the display is there again in a few milliseconds);
// - detaches as the window stops being maximized or full screen: in an event watch, on SDL_EVENT_WINDOW_RESTORED and
//   SDL_EVENT_WINDOW_LEAVE_FULLSCREEN, which come before SDL sends the new size and then ack_configure; and attaches
//   again when they come out of the queue, after both. A commit between the two has the new size in the old state, and
//   Weston, so WSLg, ends the connection for that where the old state was maximized (full screen of a maximized window
//   is both). What is left is a window that stays maximized and is given another size (a panel comes, the monitor's
//   mode changes): SDL has no event for that ahead of the size;
// - makes the window without SDL_WINDOW_OPENGL (a second EGL window on the surface) and with
//   SDL_WINDOW_HIGH_PIXEL_DENSITY (else the buffer is the desktop's size, scaled up by the compositor);
// - has it drawn again (Screen::redraw, resize) on SDL_EVENT_WINDOW_EXPOSED and SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED,
//   with a picture or without: a resize and the window's frame go on only with a commit of ours;
// - asks SDL for this system by name (SDL_HINT_VIDEO_DRIVER "wayland,x11"): by itself SDL 3.4 takes X11, by way of
//   Xwayland, on a compositor without wp_fifo_v1 (Sway among them), and there is no tearing to be had there.
#pragma once
#include <cstdint>
#include <functional>
#include <list>

struct wl_callback;
struct wl_display;
struct wl_event_queue;
struct wl_registry;
struct wl_surface;
struct wp_presentation;
struct wp_presentation_feedback;
struct wp_tearing_control_manager_v1;
struct wp_tearing_control_v1;

namespace kp::desk {

class WaylandSide {
public:
  // What came of a present.
  struct Shown {
    uint64_t id;
    bool ever;              // false: a later one took its place
    double at = 0;          // steady clock, s
    double period = 0;      // to the next refresh (0: they are not even, or not known)
    bool in_step = false;   // it waited for the display's refresh; else it may be torn
    bool zero_copy = false; // the display reads our buffer, not the compositor's
  };

  ~WaylandSide() { close(); }
  // tearing: this one is to ask for it. Not where EGL does: one object a surface, the second ends the connection.
  bool open(wl_display *display, wl_surface *surface, bool tearing, std::function<void(const Shown &)> shown);
  void close();

  bool gives_times() const { return _presentation != nullptr; }
  bool can_tear() const { return _tearing != nullptr; }
  // From the next commit on, content may go up in the middle of a refresh (the compositor may leave it at that).
  void set_async(bool on);

  // Around the call that commits present `id` (eglSwapBuffers). frame: its frame callback is asked for too.
  void before_commit(uint64_t id, bool frame);
  void after_commit();
  // Until the compositor has taken the last commit (with `frame`: until it wants another), or timeout_ms. It does not
  // want another of a window that is not to be seen, for as long as that is so.
  bool wait_taken(int timeout_ms);
  // Runs the handlers of what has come so far.
  void look() { read(0, [] { return false; }); }
  // The connection is broken: nothing more goes up, and the app has to start again.
  bool broken() const;

private:
  struct Feedback {
    WaylandSide *side;
    wp_presentation_feedback *object;
    uint64_t id;
  };
  struct Listeners;
  bool read(int timeout_ms, const std::function<bool()> &done);
  void ask(wl_callback *&slot, wl_callback *callback);

  wl_display *_display = nullptr;
  wl_event_queue *_queue = nullptr;
  wl_display *_display_here = nullptr;  // the same two, but what is made from them is on our queue
  wl_surface *_surface_here = nullptr;
  wl_registry *_registry = nullptr;
  wp_presentation *_presentation = nullptr;
  wp_tearing_control_manager_v1 *_tearing_manager = nullptr;
  wp_tearing_control_v1 *_tearing = nullptr;
  wl_callback *_frame = nullptr, *_sync = nullptr;  // null: not asked for, or come
  std::list<Feedback> _feedback;                    // asked for, not answered yet
  uint32_t _clock;                                  // whose times wp_presentation gives (clock_gettime)
  std::function<void(const Shown &)> _shown;
};

}  // namespace kp::desk
