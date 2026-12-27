// fpvDROID desktop: the picture on a Linux screen, with OpenGL ES 3 over an EGL surface of our own: on Wayland on the
// window's wl_surface, on X11 on the window. (SDL's own GL swap waits for the compositor's frame callback by itself,
// and knows nothing of what follows.)
//
// What there is to be had, from the fastest:
// - Full screen on Wayland with tearing: KWin, Sway, Hyprland, Labwc and a few more let a full-screen window change
//   what is on the screen in the middle of a refresh, where it asks for that (and where their settings allow it). Each
//   strip goes up as it comes. It is asked for whenever Vsync is off; whether it was given is seen from the answers
//   about each present (wp_presentation), and until it is, and in a window always:
// - Through the compositor, which takes one frame a refresh: the strips go up once a refresh, just before it does
//   (FramePacer).
// - X11 with no compositor: a present is copied, or flipped, to the screen at once, in a window too. With one: as it
//   comes, and the compositor has it at its next frame.
//
// The swap interval is 0, so that eglSwapBuffers never waits for the screen, on Wayland also with Vsync on: with 1 it
// waits for the compositor's word, which does not come for a window that cannot be seen, and the main thread, wanting
// the window back (Screen::detach), would wait as well. wait_room() waits for that word instead, and not for ever.
//
// A desktop that is not there (a kiosk on SDL's kmsdrm driver) has neither window: what this would need is in
// make_display().
//
// MEASURED: nothing yet on a Linux desktop. The code has run in WSLg, whose compositor sends the window over RDP, and
// against the compositor in tests/display_wayland_tests.cpp.
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <wayland-egl.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "display.h"
#include "latency.h"
#include "log.h"
#include "pacer_gles.h"
#include "paint_gles.h"
#include "parts_gles.h"
#include "wayland_gles.h"
#include "x11_gles.h"

// EGL_EXT_swap_tearing_hint is newer than the headers of most distributions
#ifndef EGL_SWAP_TEARING_HINT_EXT
#define EGL_SWAP_TEARING_HINT_EXT 0x35A0
#define EGL_SWAP_TEARING_HINT_VSYNC_EXT 0x35A1
#define EGL_SWAP_TEARING_HINT_ASYNC_EXT 0x35A2
#endif

namespace kp::desk {

namespace {

double now_s() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

bool listed(const char *extensions, const char *name) {
  const size_t n = std::strlen(name);
  for (const char *at = extensions; at && (at = std::strstr(at, name)); at += n)
    if ((at == extensions || at[-1] == ' ') && (at[n] == ' ' || at[n] == 0)) return true;
  return false;
}

class GlesDisplay final : public Display {
public:
  bool open(const NativeWindow &w, int width, int height, bool vsync, std::string &why) {
    _kind = w.kind;
    _width = width, _height = height;
    if (!open_egl(w, why) || !_painter.init(why)) return false;
    set_vsync(vsync);
    const char *gpu = reinterpret_cast<const char *>(glGetString(GL_RENDERER));
    std::string more;
    if (_kind != NativeWindow::Kind::Offscreen && !_buffer_age) more += "; no buffer age: all of it is drawn each time";
    if (_kind == NativeWindow::Kind::Wayland) {
      more += _tearing_egl ? "; may tear (EGL)" : _wayland.can_tear() ? "; may tear" : "; no tearing here";
      if (!_wayland.gives_times()) more += "; no times of presents";
    }
    KP_LOGI("display: %s, %d x %d, on %s%s", name(), width, height, gpu ? gpu : "?", more.c_str());
    return true;
  }

  ~GlesDisplay() override {
    if (_egl != EGL_NO_DISPLAY) {
      // (another Display may have been made on this thread meanwhile: its context is current again after)
      const EGLDisplay egl = eglGetCurrentDisplay();
      const EGLContext context = eglGetCurrentContext();
      const EGLSurface draw = eglGetCurrentSurface(EGL_DRAW), read = eglGetCurrentSurface(EGL_READ);
      const bool ours = _context != EGL_NO_CONTEXT && !_lost && eglMakeCurrent(_egl, _surface, _surface, _context);
      _painter.destroy(ours);
      if (ours && _room) glDeleteSync(_room);
      if (ours) drop_texture();
      eglMakeCurrent(_egl, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
      if (_surface != EGL_NO_SURFACE) eglDestroySurface(_egl, _surface);
      if (_context != EGL_NO_CONTEXT) eglDestroyContext(_egl, _context);
      if (_egl_window) wl_egl_window_destroy(_egl_window);
      if (context != EGL_NO_CONTEXT && context != _context) eglMakeCurrent(egl, draw, read, context);
    }
    _wayland.close();
  }

  const char *name() const override {
    switch (_kind) {
      case NativeWindow::Kind::Wayland: return "OpenGL ES (Wayland)";
      case NativeWindow::Kind::X11: return "OpenGL ES (X11)";
      default: return "OpenGL ES (off screen)";
    }
  }

  bool resize(int width, int height) override {
    _width = width, _height = height;
    if (_egl_window && width > 0 && height > 0) wl_egl_window_resize(_egl_window, width, height, 0, 0);
    if (_kind == NativeWindow::Kind::Offscreen) drop_texture();
    _history.forget();
    return !_lost;
  }

  void set_vsync(bool on) override {
    _vsync = on;
    if (_kind == NativeWindow::Kind::Offscreen) return;
    eglSwapInterval(_egl, on && _kind == NativeWindow::Kind::X11 ? 1 : 0);
    if (_kind != NativeWindow::Kind::Wayland) return;
    _asks_to_tear = !on && (_tearing_egl || _wayland.can_tear());
    if (_tearing_egl)
      eglSurfaceAttrib(_egl, _surface, EGL_SWAP_TEARING_HINT_EXT,
                       on ? EGL_SWAP_TEARING_HINT_VSYNC_EXT : EGL_SWAP_TEARING_HINT_ASYNC_EXT);
    _wayland.set_async(!on);
    if (on) _torn = false;
  }

  bool wait_room(int timeout_ms) override {
    if (lost(now_s())) return true;  // present() says so
    const double until = now_s() + timeout_ms * 1e-3;
    // The GPU has done what the last present asked of it: else presents would queue, and the picture grow old in there.
    if (_room) {
      const auto ns = static_cast<GLuint64>(timeout_ms) * 1000000;
      if (glClientWaitSync(_room, GL_SYNC_FLUSH_COMMANDS_BIT, ns) == GL_TIMEOUT_EXPIRED) return false;
      glDeleteSync(_room);
      _room = nullptr;
    }
    // The compositor has taken it. (Mesa waits for the same at the next eglSwapBuffers, with the newest rows left out.)
    if (_kind == NativeWindow::Kind::Wayland)
      return _wayland.wait_taken(std::max(0, static_cast<int>((until - now_s()) * 1e3)));
    return true;
  }

  double due(double now) override {
    if (_kind != NativeWindow::Kind::Wayland || _vsync) return 0;
    _wayland.look();
    return _torn ? 0 : _pacer.due(now);
  }

  void picture(const uint8_t *rgbx, int width, int height, int y0, int y1) override {
    _painter.picture(rgbx, width, height, y0, y1);
  }
  void layer(std::shared_ptr<const PictureLayer> l) override { _painter.layer(std::move(l)); }
  void card(const uint8_t *rgbx, int width, int height) override { _painter.card(rgbx, width, height); }
  void ui(const uint8_t *rgba, int width, int height, size_t stride, const RectI *changed, int n) override {
    _painter.ui(rgba, width, height, stride, changed, n);
  }

  Presented present(const Composition &c, const RectI *changed, int n) override {
    Presented p;
    p.t = now_s();
    if (lost(p.t)) return p.result = Presented::Result::Lost, p;
    if (_width <= 0 || _height <= 0) return p.result = Presented::Result::Skipped, p;

    // The buffer that is drawn into: its size (X11's follows the window by itself, ahead of resize()), and how many
    // presents ago it was on the screen (0: nothing is known of what is in it)
    GLuint target = 0;
    EGLint width = _width, height = _height, age = 0;
    if (_kind == NativeWindow::Kind::Offscreen) {
      age = _fbo ? 1 : 0;
      target = texture();
    } else {
      if (_buffer_age && !eglQuerySurface(_egl, _surface, EGL_BUFFER_AGE_EXT, &age)) age = 0;
      eglQuerySurface(_egl, _surface, EGL_WIDTH, &width);
      eglQuerySurface(_egl, _surface, EGL_HEIGHT, &height);
    }
    Parts fresh;
    fresh.all = n < 0 || width != _drawn_width || height != _drawn_height;
    for (int i = 0; i < n; i++) fresh.add(changed[i].cut({0, 0, width, height}));
    _drawn_width = width, _drawn_height = height;
    const Parts parts = _history.to_draw(fresh, age);
    const RectI all{0, 0, width, height};
    _painter.draw(target, width, height, c, parts.all ? &all : parts.r.data(), parts.all ? 1 : parts.n);
    if (_room) glDeleteSync(_room);
    _room = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);

    if (_kind == NativeWindow::Kind::Offscreen) {
      glFlush();
      return p;
    }
    p.id = ++_id;
    if (_kind == NativeWindow::Kind::Wayland) _wayland.before_commit(p.id, _vsync);
    const bool swapped = swap(fresh, height);
    const double began = p.t;
    p.t = now_s();
    if (!swapped) {
      const EGLint e = eglGetError();
      KP_LOGW("display: eglSwapBuffers failed (0x%x)", e);
      _lost = e == EGL_CONTEXT_LOST || e == EGL_BAD_SURFACE || e == EGL_BAD_NATIVE_WINDOW || e == EGL_BAD_ALLOC;
      p.result = _lost ? Presented::Result::Lost : Presented::Result::Skipped;
      _history.forget();
      return p;
    }
    const double refresh = refresh_hz() > 0 ? 1. / refresh_hz() : 0;
    if (_kind == NativeWindow::Kind::Wayland) {
      _wayland.after_commit();
      _fates[p.id % _fates.size()] = {p.id, LatencyMeter::kPending};
      if (_torn) {
        p.expected = p.t + refresh / 2;  // (where the scan is just then is not known: half a refresh away on average)
      } else if (const double at = _pacer.presented(p.id, began); at > 0) {
        p.expected = at + refresh / 2;
      }
    } else if (!_vsync && refresh > 0 && _x11.way(p.t) == X11Side::Way::Direct) {
      p.expected = p.t + refresh / 2;
    }
    return p;
  }

  int64_t shown_at(uint64_t id) override {
    const Fate &f = _fates[id % _fates.size()];
    if (!gives_shown_times() || id == 0) return LatencyMeter::kUnknown;
    if (f.id == id && f.at == LatencyMeter::kPending) _wayland.look();
    return f.id == id ? f.at : LatencyMeter::kUnknown;
  }
  bool gives_shown_times() const override { return _wayland.gives_times(); }

  float refresh_hz() override {
    if (_kind == NativeWindow::Kind::X11) return _x11.refresh_hz(now_s());
    return _refresh > 0 ? static_cast<float>(1 / _refresh) : 0;
  }

  Path path() override {
    if (_kind != NativeWindow::Kind::X11) return _path;
    switch (_x11.way(now_s())) {
      case X11Side::Way::Direct: return Path::Direct;
      case X11Side::Way::Composited: return Path::Composited;
      default: return Path::Unknown;
    }
  }

  bool read_back(std::vector<uint8_t> &rgbx, int &width, int &height) override {
    if (_kind != NativeWindow::Kind::Offscreen || !_fbo) return false;
    width = _width, height = _height;
    const size_t line = static_cast<size_t>(width) * 4;
    std::vector<uint8_t> up(line * height);
    glBindFramebuffer(GL_FRAMEBUFFER, _fbo);
    glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, up.data());
    rgbx.resize(up.size());
    for (int y = 0; y < height; y++) std::memcpy(&rgbx[y * line], &up[(height - 1 - y) * line], line);
    return glGetError() == GL_NO_ERROR;
  }

private:
  // ---- EGL ----
  bool open_egl(const NativeWindow &w, std::string &why) {
    const auto failed = [&](const char *what) {
      char code[16];
      std::snprintf(code, sizeof code, " (0x%x)", eglGetError());
      why = std::string(what) + code;
      return false;
    };
    const char *client = eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS);
    EGLint surface_type = EGL_WINDOW_BIT, visual = 0;
    switch (_kind) {
      case NativeWindow::Kind::Wayland:
        if (!w.display || !w.window) return why = "no Wayland surface", false;
        _egl = eglGetPlatformDisplay(EGL_PLATFORM_WAYLAND_KHR, w.display, nullptr);
        break;
      case NativeWindow::Kind::X11:
        if (!_x11.open(w.display, reinterpret_cast<uintptr_t>(w.window), why)) return false;
        visual = static_cast<EGLint>(_x11.visual());
        _egl = eglGetPlatformDisplay(EGL_PLATFORM_X11_KHR, _x11.connection(), nullptr);
        break;
      default:
        // (w.window: which GPU, for the tests, from 1; 0: the system's choice. Here that is the only one there is.)
        if (reinterpret_cast<intptr_t>(w.window) > 1) return why = "there is no such GPU", false;
        surface_type = 0;
        _egl = listed(client, "EGL_MESA_platform_surfaceless")
                   ? eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, nullptr)
                   : eglGetDisplay(EGL_DEFAULT_DISPLAY);
    }
    // Never eglTerminate: EGL has one display for a connection, whoever asks for it (the next of us, while this one
    // goes); a window let go of and taken back, as for each change to full screen, has the driver there already; and a
    // driver unloaded by it crashed the thread as that ended (Mesa's d3d12, in WSL).
    if (_egl == EGL_NO_DISPLAY || !eglInitialize(_egl, nullptr, nullptr)) return failed("EGL does not start");
    const char *has = eglQueryString(_egl, EGL_EXTENSIONS);
    const EGLConfig config = pick_config(surface_type, visual);
    if (!config) return failed("EGL has no OpenGL ES 3 config for the window");

    // A GPU that was reset takes the context with it; asked for like this it says so, and the app goes on with another.
    const EGLint robust[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_CONTEXT_OPENGL_RESET_NOTIFICATION_STRATEGY_EXT,
                             EGL_LOSE_CONTEXT_ON_RESET_EXT, EGL_NONE};
    const EGLint plain[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    if (listed(has, "EGL_EXT_create_context_robustness"))
      _context = eglCreateContext(_egl, config, EGL_NO_CONTEXT, robust);
    const bool tells = _context != EGL_NO_CONTEXT;
    if (!tells) _context = eglCreateContext(_egl, config, EGL_NO_CONTEXT, plain);
    if (_context == EGL_NO_CONTEXT) return failed("no OpenGL ES 3 context");

    if (_kind == NativeWindow::Kind::Wayland) {
      auto *const surface = static_cast<wl_surface *>(w.window);
      _egl_window = wl_egl_window_create(surface, std::max(_width, 1), std::max(_height, 1));
      if (_egl_window)
        _surface = eglCreateWindowSurface(_egl, config, reinterpret_cast<EGLNativeWindowType>(_egl_window), nullptr);
    } else if (_kind == NativeWindow::Kind::X11) {
      _surface = eglCreateWindowSurface(_egl, config, static_cast<EGLNativeWindowType>(_x11.window()), nullptr);
    } else if (!listed(has, "EGL_KHR_surfaceless_context")) {
      const EGLint size[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
      _surface = eglCreatePbufferSurface(_egl, config, size);  // only for the context to have one
    }
    if (_surface == EGL_NO_SURFACE && _kind != NativeWindow::Kind::Offscreen) return failed("no surface on the window");
    if (!eglMakeCurrent(_egl, _surface, _surface, _context)) return failed("the context does not become current");

    if (tells) _reset_status = reinterpret_cast<ResetStatus>(eglGetProcAddress("glGetGraphicsResetStatusEXT"));
    if (_kind == NativeWindow::Kind::Offscreen) return true;
    _buffer_age = listed(has, "EGL_EXT_buffer_age") || listed(has, "EGL_KHR_partial_update");
    if (listed(has, "EGL_KHR_swap_buffers_with_damage"))
      _swap_damage = reinterpret_cast<SwapDamage>(eglGetProcAddress("eglSwapBuffersWithDamageKHR"));
    else if (listed(has, "EGL_EXT_swap_buffers_with_damage"))
      _swap_damage = reinterpret_cast<SwapDamage>(eglGetProcAddress("eglSwapBuffersWithDamageEXT"));
    if (_kind == NativeWindow::Kind::Wayland) {
      _tearing_egl = listed(has, "EGL_EXT_swap_tearing_hint");
      if (!_wayland.open(static_cast<wl_display *>(w.display), static_cast<wl_surface *>(w.window), !_tearing_egl,
                         [this](const WaylandSide::Shown &s) { shown(s); }))
        return why = "the Wayland connection does not answer", false;
    }
    return true;
  }

  // 8 bits a colour, and the least besides: no multisampling, no alpha (the compositor would have to look through the
  // window, and could not hand its buffer to the display), no depth or stencil buffer. visual: the window's on X11,
  // which the config's must be; else 0.
  EGLConfig pick_config(EGLint surface_type, EGLint visual) const {
    const EGLint want[] = {EGL_SURFACE_TYPE, surface_type, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
                           EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE};
    EGLint n = 0;
    if (!eglChooseConfig(_egl, want, nullptr, 0, &n) || n < 1) return nullptr;
    std::vector<EGLConfig> all(n);
    if (!eglChooseConfig(_egl, want, all.data(), n, &n)) return nullptr;
    EGLConfig best = nullptr;
    int least = 1 << 30;
    for (EGLint i = 0; i < n; i++) {
      const auto get = [&](EGLint what) {
        EGLint v = 0;
        eglGetConfigAttrib(_egl, all[i], what, &v);
        return v;
      };
      if (visual && get(EGL_NATIVE_VISUAL_ID) != visual) continue;
      if (!visual && (get(EGL_RED_SIZE) != 8 || get(EGL_GREEN_SIZE) != 8 || get(EGL_BLUE_SIZE) != 8)) continue;
      const int cost = (get(EGL_SAMPLES) > 0 ? 100 : 0) + (get(EGL_ALPHA_SIZE) > 0 ? 10 : 0) +
                       (get(EGL_DEPTH_SIZE) > 0 ? 2 : 0) + (get(EGL_STENCIL_SIZE) > 0 ? 1 : 0);
      if (cost < least) best = all[i], least = cost;
    }
    return best;
  }

  bool swap(const Parts &fresh, int height) {
    if (!_swap_damage || fresh.all || fresh.n == 0) return eglSwapBuffers(_egl, _surface);
    std::array<EGLint, Parts::kMost * 4> r;  // x, y from the bottom, width, height
    for (int i = 0; i < fresh.n; i++) {
      const RectI &f = fresh.r[i];
      r[i * 4] = f.x0, r[i * 4 + 1] = height - f.y1, r[i * 4 + 2] = f.width(), r[i * 4 + 3] = f.height();
    }
    return _swap_damage(_egl, _surface, r.data(), fresh.n);
  }

  bool lost(double now) {
    if (_lost) return true;
    if (_kind == NativeWindow::Kind::Wayland && _wayland.broken()) {
      KP_LOGE("display: the Wayland connection is broken");
      _lost = true;
    }
    if (_reset_status && now - _reset_looked > 0.25) {  // (it asks the kernel)
      _reset_looked = now;
      if (const GLenum why = _reset_status(); why != GL_NO_ERROR) {
        KP_LOGE("display: the GPU was reset (0x%x)", why);
        _lost = true;
      }
    }
    return _lost;
  }

  // ---- Wayland: what became of a present ----
  void shown(const WaylandSide::Shown &s) {
    if (Fate &f = _fates[s.id % _fates.size()]; f.id == s.id)
      f.at = s.ever ? static_cast<int64_t>(s.at * 1e9) : LatencyMeter::kDropped;
    if (!s.ever) return _pacer.dropped(s.id);
    if (s.period > 0) _refresh = s.period;
    const bool torn = _asks_to_tear && !s.in_step;
    const Path path = torn || s.zero_copy ? Path::Direct : Path::Composited;
    if ((torn != _torn || path != _path) && s.at - _told > 1) {  // (a compositor may go to and fro)
      _told = s.at;
      KP_LOGI("display: %s", torn ? "presents go up as they come, torn"
                                  : path == Path::Direct ? "our own buffers are on the screen, one a refresh"
                                                         : "by way of the compositor, one a refresh");
    }
    _torn = torn, _path = path;
    if (!torn) _pacer.shown(s.id, s.at, s.period);
  }

  // ---- off screen ----
  GLuint texture() {
    if (_fbo) return _fbo;
    glGenTextures(1, &_texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, _texture);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, _width, _height);
    glGenFramebuffers(1, &_fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, _fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, _texture, 0);
    return _fbo;
  }
  void drop_texture() {
    if (_fbo) glDeleteFramebuffers(1, &_fbo);
    if (_texture) glDeleteTextures(1, &_texture);
    _fbo = _texture = 0;
  }

  using SwapDamage = EGLBoolean (*)(EGLDisplay, EGLSurface, const EGLint *, EGLint);
  using ResetStatus = GLenum (*)();
  struct Fate {
    uint64_t id = 0;
    int64_t at = LatencyMeter::kUnknown;  // ns, or LatencyMeter's codes
  };

  NativeWindow::Kind _kind = NativeWindow::Kind::None;
  int _width = 0, _height = 0;
  bool _vsync = false, _lost = false;
  EGLDisplay _egl = EGL_NO_DISPLAY;
  EGLContext _context = EGL_NO_CONTEXT;
  EGLSurface _surface = EGL_NO_SURFACE;
  bool _buffer_age = false;
  SwapDamage _swap_damage = nullptr;
  ResetStatus _reset_status = nullptr;
  double _reset_looked = 0;

  Painter _painter;
  GLsync _room = nullptr;             // the last present's drawing is done
  PartsHistory _history;
  int _drawn_width = 0, _drawn_height = 0;
  GLuint _texture = 0, _fbo = 0;      // off screen

  X11Side _x11;
  wl_egl_window *_egl_window = nullptr;
  WaylandSide _wayland;
  FramePacer _pacer;
  bool _tearing_egl = false;          // EGL asks the compositor for it (then we must not)
  bool _asks_to_tear = false;
  bool _torn = false;                 // ... and it was done, with the latest present that is known to have been shown
  Path _path = Path::Unknown;
  double _told = 0;                   // when the log was last told of a change of those
  double _refresh = 0;                // s, as the compositor gave it
  uint64_t _id = 0;
  std::array<Fate, 256> _fates;       // of the latest presents
};

}  // namespace

// `w` on the thread that is to draw: the context is current on that one from here on.
//
// None: SDL's kmsdrm driver (no desktop, the whole screen this app's own) gives no window but a DRM device and a
// gbm_device (SDL_PROP_WINDOW_KMSDRM_*). A display for it would be EGL on that gbm_device (EGL_PLATFORM_GBM_KHR), a
// gbm_surface as large as the mode, and after each eglSwapBuffers drmModeAddFB2 and drmModePageFlip with
// DRM_MODE_PAGE_FLIP_ASYNC, whose events give shown_at; this shader and the strips as they are. SDL sets the mode at
// its own first swap, so that would be ours to do too, on the device it holds (DRM master).
std::unique_ptr<Display> make_display(const NativeWindow &w, int width, int height, bool vsync, std::string &why) {
  using Kind = NativeWindow::Kind;
  if (w.kind != Kind::Wayland && w.kind != Kind::X11 && w.kind != Kind::Offscreen) {
    why = "neither a Wayland nor an X11 window";
    return nullptr;
  }
  auto d = std::make_unique<GlesDisplay>();
  if (!d->open(w, width, height, vsync, why)) return nullptr;
  return d;
}

}  // namespace kp::desk
