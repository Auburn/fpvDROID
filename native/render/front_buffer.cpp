// fpvDROID screen: front-buffer drawing. See front_buffer.h.
#include "front_buffer.h"

#include <EGL/eglext.h>
#include <GLES3/gl3.h>

#include <algorithm>

#include "egl_ext.h"
#include "log.h"

namespace kp {

namespace {
constexpr char kMutable[] = "EGL_KHR_mutable_render_buffer";
constexpr char kAutoRefresh[] = "EGL_ANDROID_front_buffer_auto_refresh";
constexpr char kFrameTimes[] = "EGL_ANDROID_get_frame_timestamps";
}  // namespace

bool FrontBuffer::config_can(EGLDisplay dpy, EGLConfig cfg) {
  EGLint type = 0;
  return eglGetConfigAttrib(dpy, cfg, EGL_SURFACE_TYPE, &type) && (type & EGL_MUTABLE_RENDER_BUFFER_BIT_KHR);
}

bool FrontBuffer::available(EGLDisplay dpy) { return egl_has(dpy, kMutable); }

bool FrontBuffer::start(EGLDisplay dpy, EGLSurface surf, EGLContext ctx, EGLConfig cfg, bool auto_refresh) {
  _on = false;
  _check = Check::Done;
  _swaps = 0;
  _dpy = dpy;
  _surf = surf;
  const bool has = available(dpy);
  if (!has || !config_can(dpy, cfg)) {
    KP_LOGI("screen: no front-buffer drawing (%s): strips go up once a refresh",
            has ? "the EGL config cannot be single-buffered" : "EGL has no EGL_KHR_mutable_render_buffer");
    return false;
  }
  if (!eglSurfaceAttrib(dpy, surf, EGL_RENDER_BUFFER, EGL_SINGLE_BUFFER)) {
    KP_LOGW("screen: front-buffer drawing: the surface cannot be single-buffered (0x%x)", eglGetError());
    return false;
  }
  _next_id = egl_has(dpy, kFrameTimes)
                 ? reinterpret_cast<PFNEGLGETNEXTFRAMEIDANDROIDPROC>(eglGetProcAddress("eglGetNextFrameIdANDROID"))
                 : nullptr;
  if (!_next_id) auto_refresh = true;  // whether the swaps reach the compositor cannot be seen: as before
  // set either way: the window may have had it from a surface before this one
  const EGLint ask = auto_refresh ? EGL_TRUE : EGL_FALSE;
  const bool refresh = egl_has(dpy, kAutoRefresh) &&
                       eglSurfaceAttrib(dpy, surf, EGL_FRONT_BUFFER_AUTO_REFRESH_ANDROID, ask) && auto_refresh;
  // single-buffered from the next swap on: of a black screen
  EGLint w = 0, h = 0;
  eglQuerySurface(dpy, surf, EGL_WIDTH, &w);
  eglQuerySurface(dpy, surf, EGL_HEIGHT, &h);
  glDisable(GL_SCISSOR_TEST);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glViewport(0, 0, std::max(w, 1), std::max(h, 1));
  glClearColor(0, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  eglSwapBuffers(dpy, surf);
  EGLint buffer = 0;
  eglQueryContext(dpy, ctx, EGL_RENDER_BUFFER, &buffer);
  _on = buffer == EGL_SINGLE_BUFFER;
  KP_LOGI("screen: front-buffer drawing %s (compositor auto refresh %s)",
          _on ? "on" : "not on: the surface stayed double-buffered", refresh ? "on" : "off");
  if (_on && !refresh) {  // from here on each swap should move the window's frame number on: see that it does
    _frame0 = next_frame();
    _check = Check::Pending;
  }
  return _on;
}

uint64_t FrontBuffer::next_frame() const {
  EGLuint64KHR id = 0;
  return _next_id && _next_id(_dpy, _surf, &id) ? id : 0;
}

bool FrontBuffer::swap() {
  if (!eglSwapBuffers(_dpy, _surf)) return false;
  if (_check != Check::Pending) return true;
  const uint64_t f = next_frame();
  if (f != 0 && f != _frame0) {
    _check = Check::Done;
    KP_LOGI("screen: front-buffer drawing: each swap goes to the compositor");
  } else if (++_swaps >= kChecks) {
    _check = Check::Lost;
    KP_LOGW("screen: front-buffer drawing: %d swaps did not reach the compositor (next frame %llu): again, with "
            "auto refresh", _swaps, static_cast<unsigned long long>(f));
  }
  return true;
}

bool FrontBuffer::wait_drawn(int timeout_ms) {
  GLsync s = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
  if (!s) {
    glFinish();
    return true;
  }
  const GLenum r = glClientWaitSync(s, GL_SYNC_FLUSH_COMMANDS_BIT, static_cast<GLuint64>(timeout_ms) * 1000000);
  glDeleteSync(s);
  return r == GL_ALREADY_SIGNALED || r == GL_CONDITION_SATISFIED;
}

}  // namespace kp
