// Android DVR input, for analog and HDZero pictures alike. The activity owns a Session until both codec workers finish.
// The decoder keeps each picture shown in the session's queue (keep_dvr_picture, the Radio's PictureKeeper). The input
// worker, alone with the codec's EGL surface in a context of its own, draws each picture resized into the encoder
// (Session::run). It finds the picture on the GPU already: the screen uploaded it, and copies its lines there, as
// they come, to a texture of the picture's own that the two contexts share (dvr_share.h). Only what the screen did
// not have of it is uploaded from the queue's picture: lines the next picture had overwritten before the screen
// looked (a screen most of a picture behind), or all of a picture the screen passed by. What
// lies over the picture on the screen (Frame::layer: HDZero's OSD) is not in it: the worker lays it on, where it is
// recorded (record_dvr_layer), from a texture of its own that takes only the lines that change.
// A clip ends at detach: the app's Stop, or end_dvr_clip when the picture goes elsewhere; or when the picture's size
// changes (another standard or HDZero mode: DvrQueue::changed). Either way its queue is drawn out first.
#include "dvr.h"
#include "dvr_queue.h"
#include "dvr_resample.h"
#include "dvr_share.h"
#include "log.h"
#include "thread_placement.h"
#include "video_renderer.h"
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <android/native_window_jni.h>
#include <jni.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <memory>
#include <mutex>

namespace {
using Clock = std::chrono::steady_clock;
// A picture waits for the screen's copy of it this long at most, and only while no more than kMayWait pictures are in
// the queue: on a busy phone the screen is a picture or two behind the decoder, and the clip's times are the capture's.
constexpr auto kAwaitScreen = std::chrono::milliseconds(50);
constexpr unsigned kMayWait = 2;

struct Session;
// The screen's side of the shared textures. Its thread only tries the lock, after a present.
std::mutex share_m;
EGLContext screen_context = EGL_NO_CONTEXT;  // under share_m, as are the next two
uint64_t screen_contexts = 0;                // another number with each: a new one may have an old one's handle
Session *sharing = nullptr;                  // the session whose textures the screen copies to
std::atomic<bool> layer_recorded{true};      // kp::record_dvr_layer

struct Session {
  Session(int w, int h) : width(w), height(h), queue(w, h) {}
  const int width, height;  // the decoder's pictures: analog's 720 samples a line, an HDZero mode's pixels
  kp::DvrQueue queue;
  std::atomic<bool> detached{false};  // set under gate; no picture comes after it
  EGLDisplay display = EGL_NO_DISPLAY;
  EGLContext context = EGL_NO_CONTEXT;
  EGLSurface surface = EGL_NO_SURFACE;
  ANativeWindow *window = nullptr;
  PFNEGLPRESENTATIONTIMEANDROIDPROC timestamp = nullptr;
  GLuint texture = 0;                   // its own texture, for a picture the screen passed by
  uint64_t group = 0;                   // the screen's context it shares textures with (screen_contexts; 0: none)
  kp::DvrTextures shared;
  kp::LayerTexture layer;               // what lies over the pictures, where it is recorded
  kp::DvrResample resample;
  kp::CoreKeeper cores;  // the input worker's: on the slow cores (kp::calm_thread)
  unsigned from_screen = 0, patched = 0, uploaded = 0;  // pictures: the screen's; with lines sent again; sent whole
  uint64_t pixels_sent = 0;
  int64_t first_ns = -1, pts_ns = -1000;

  // On the input worker: its EGL context on the encoder's surface, out_w x out_h. A raster of fewer lines than the
  // decoder's (NTSC's 480 or HDZero 540's 528, for encoders that take only multiples of 16) leaves out as many at the
  // top as at the bottom. False: the surface cannot be drawn to (close_surface() lets go of what was made).
  bool open(JNIEnv *env, jobject target, int out_w, int out_h) {
    cores = kp::calm_thread("DVR input");  // (ART gives a Java thread its own priority at its start, whatever its starter's)
    window = ANativeWindow_fromSurface(env, target);
    EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (!window || d == EGL_NO_DISPLAY || !eglInitialize(d, nullptr, nullptr)) return false;
    display = d;
    const EGLint attrs[] = {EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_RECORDABLE_ANDROID, EGL_TRUE, EGL_NONE};
    EGLConfig config;
    EGLint count;
    if (!eglChooseConfig(d, attrs, &config, 1, &count) || !count) return false;
    // behind the screen's context in the GPU's queue, where it has such an order
    const char *ext = eglQueryString(d, EGL_EXTENSIONS);
    const bool order = ext && std::strstr(ext, "EGL_IMG_context_priority");
    const EGLint version[] = {EGL_CONTEXT_CLIENT_VERSION, 3, order ? EGL_CONTEXT_PRIORITY_LEVEL_IMG : EGL_NONE,
                              EGL_CONTEXT_PRIORITY_LOW_IMG, EGL_NONE};
    {
      std::lock_guard l(share_m);
      if (screen_context != EGL_NO_CONTEXT) context = eglCreateContext(d, config, screen_context, version);
      if (context != EGL_NO_CONTEXT) group = screen_contexts;
    }
    if (context == EGL_NO_CONTEXT) context = eglCreateContext(d, config, EGL_NO_CONTEXT, version);
    surface = eglCreateWindowSurface(d, config, window, nullptr);
    if (surface == EGL_NO_SURFACE || context == EGL_NO_CONTEXT || !eglMakeCurrent(d, surface, surface, context))
      return false;
    timestamp = reinterpret_cast<PFNEGLPRESENTATIONTIMEANDROIDPROC>(eglGetProcAddress("eglPresentationTimeANDROID"));
    EGLint w = 0, h = 0;
    if (!timestamp || !eglQuerySurface(d, surface, EGL_WIDTH, &w) || !eglQuerySurface(d, surface, EGL_HEIGHT, &h))
      return false;
    if (w != out_w || h != out_h || h < 1 || h > height || (height - h) % 2) return false;
    if (!resample.init(width, (height - h) / 2, w, h)) return false;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, width, height);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    // The draw tried once before the codec is taken. Without a swap it queues no sample: no blank first picture.
    resample.draw();
    if (glGetError() != GL_NO_ERROR) return false;
    bool share = group && shared.init(width, height);
    if (share) {
      std::lock_guard l(share_m);
      if ((share = group == screen_contexts)) sharing = this;
    }
    KP_LOGI("DVR input: %s", share ? "pictures from the screen's textures" : "uploads every picture");
    return true;
  }

  // On the input worker after open(): every picture the decoder keeps into the encoder, until the clip ends and its
  // queue is drawn out. 0: the clip has ended; -1: a graphics error (the encoder took no more).
  int run() {
    for (auto look = Clock::now() + std::chrono::seconds(1);;) {
      if (Clock::now() >= look) {  // the OS takes back the ask for the slow cores when it moves the app (CoreKeeper)
        cores.look();
        look = Clock::now() + std::chrono::seconds(1);
      }
      // Both read before the queue: once either is set no picture comes, so a queue empty after it is the end.
      const bool ending = detached.load(std::memory_order_acquire) || queue.changed.load(std::memory_order_acquire);
      if (const auto *p = queue.front()) {
        const kp::DvrTextures::Slot *slot = nullptr;
        if (const auto left = find(*p, ending, slot); left > Clock::duration::zero()) {
          queue.wait_for(left);  // (dvr_presented wakes it)
          continue;
        }
        if (!draw(*p, slot)) return -1;
        continue;
      }
      if (ending) return 0;
      queue.wait_for(std::chrono::milliseconds(100));  // (a wake comes with each picture, and at the end)
    }
  }

  // The screen's copy of the picture in front, if it has made one; if it may yet, how long to wait for it (0: draw
  // now). Not waited for with the queue filling up, nor at the clip's end.
  Clock::duration find(const kp::DvrQueue::Picture &p, bool ending, const kp::DvrTextures::Slot *&slot) {
    if (!group || !p.shown_id) return {};
    std::lock_guard l(share_m);
    if (sharing != this) return {};  // the screen has another context now
    slot = shared.find(p.shown_id);
    const auto left = p.kept_at + kAwaitScreen - Clock::now();
    if (!slot && !ending && shared.may_come(p.shown_id) && queue.waiting() <= kMayWait && left > Clock::duration::zero())
      return left;
    shared.passed(p.shown_id);
    return {};
  }

  // The picture into the encoder, from the screen's copy of it where there is one. It stays the queue's slot until
  // release(): glTexSubImage2D has copied out what it takes by the time it returns.
  bool draw(const kp::DvrQueue::Picture &p, const kp::DvrTextures::Slot *slot) {
    const bool layered = layer_recorded && p.layer && p.layer->width == width && p.layer->height == height &&
                         layer.bind(p.layer, kp::DvrResample::kLayerUnit);
    if (slot) glWaitSync(slot->fence, 0, GL_TIMEOUT_IGNORED);  // the GPU's wait, not this thread's
    glBindTexture(GL_TEXTURE_2D, slot ? slot->texture : texture);
    const int lo = slot ? slot->missing_lo : 0, lines = (slot ? slot->missing_hi : height) - lo;
    if (lines)
      glTexSubImage2D(GL_TEXTURE_2D, 0, 0, lo, width, lines, GL_RGBA, GL_UNSIGNED_BYTE,
                      p.rgbx->data() + size_t(lo) * width * 4);
    pixels_sent += uint64_t(lines) * width;
    ++(!slot ? uploaded : lines ? patched : from_screen);
    resample.draw(layered);
    if (first_ns < 0) first_ns = p.captured_ns;
    pts_ns = std::max<int64_t>(pts_ns + 1000, p.captured_ns - first_ns);
    const bool ok = glGetError() == GL_NO_ERROR && timestamp(display, surface, pts_ns) && eglSwapBuffers(display, surface);
    if (slot) {
      std::lock_guard l(share_m);
      shared.release(slot);
    }
    queue.release();
    return ok;
  }

  void close_surface() {
    {
      std::lock_guard l(share_m);
      if (sharing == this) sharing = nullptr;
    }
    if (display != EGL_NO_DISPLAY) {
      if (context != EGL_NO_CONTEXT && eglGetCurrentContext() == context) {
        shared.destroy();
        layer.destroy();
        resample.destroy();
        if (texture) glDeleteTextures(1, &texture);
      }
      eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
      if (surface != EGL_NO_SURFACE) eglDestroySurface(display, surface);
      if (context != EGL_NO_CONTEXT) eglDestroyContext(display, context);
      eglTerminate(display);
      eglReleaseThread();
    }
    if (window) ANativeWindow_release(window);
    if (from_screen + patched + uploaded)
      KP_LOGI("DVR input: %u pictures from the screen's texture, %u with lines sent again, %u uploaded whole; %.1f MiB "
              "uploaded", from_screen, patched, uploaded, pixels_sent * 4.0 / (1024 * 1024));
    display = EGL_NO_DISPLAY;
    context = EGL_NO_CONTEXT;
    surface = EGL_NO_SURFACE;
    window = nullptr;
    texture = 0;
    group = 0;
  }
};

// The sessions as the decode thread and the controls see them. A session is attached (active: it takes pictures)
// once its encoder's surface has opened, not at begin(): opening the MediaStore file and starting the codec take a
// while, and pictures kept before then would only fill the queue and count as drops. gate is taken only to attach
// and to detach; the decoder only tries it, and a picture that finds it taken is not the clip's. Detach therefore
// waits out the last keep() before the activity can dispose of the session.
std::mutex gate;
std::atomic<Session *> active{nullptr};
Session *begun = nullptr;  // under gate: the session begun and not detached yet, attached or not
Session *session(jlong handle) { return reinterpret_cast<Session *>(handle); }

void detach(Session *s) {  // under gate
  s->detached.store(true, std::memory_order_release);
  if (active.load() == s) active.store(nullptr);
  if (begun == s) begun = nullptr;
  s->queue.wake();  // the input worker draws out what is queued without waiting out its sleep
}
}  // namespace

void kp::dvr_screen_context(EGLContext context) {
  std::lock_guard l(share_m);
  screen_context = context;
  ++screen_contexts;
  sharing = nullptr;  // a clip under way uploads its pictures from here on
}

void kp::dvr_presented(VideoRenderer &renderer, const ShownCopies &copies) {
  std::unique_lock l(share_m, std::try_to_lock);
  if (!l.owns_lock() || !sharing) return;
  bool look = false;
  for (int i = 0; i < copies.count; i++)
    look |= sharing->shared.put(copies.lines[i], [&](GLuint texture, int w, int h, int lo, int hi) {
      return renderer.copy_lines(texture, w, h, lo, hi);
    });
  if (look) sharing->queue.wake();
}

void kp::record_dvr_layer(bool on) { layer_recorded = on; }

void kp::keep_dvr_picture(const Frame &f, PictureBuffer &picture, uint64_t shown_id) {
  if (!active.load(std::memory_order_relaxed)) return;  // not recording: no lock tried
  std::unique_lock l(gate, std::try_to_lock);
  if (!l.owns_lock()) return;
  if (auto *s = active.load(std::memory_order_relaxed)) s->queue.keep(f, picture, shown_id);
}

void kp::end_dvr_clip() {
  std::lock_guard l(gate);
  if (begun) detach(begun);
}

extern "C" {
JNIEXPORT jlong JNICALL Java_com_fpvdroid_app_DvrInput_begin(JNIEnv *, jobject, jint width, jint height) {
  if (width < 1 || height < 1) return 0;
  try {
    auto *s = new Session(width, height);
    std::lock_guard l(gate);
    if (begun) detach(begun);  // (one clip at a time: an earlier one not stopped yet ends here)
    begun = s;
    return reinterpret_cast<jlong>(s);
  } catch (const std::bad_alloc &) { return 0; }
}
JNIEXPORT void JNICALL Java_com_fpvdroid_app_DvrInput_detach(JNIEnv *, jobject, jlong h) {
  std::lock_guard l(gate);
  detach(session(h));
}
JNIEXPORT jboolean JNICALL Java_com_fpvdroid_app_DvrInput_stopped(JNIEnv *, jobject, jlong h) {
  return session(h)->detached.load(std::memory_order_acquire);
}
JNIEXPORT jboolean JNICALL Java_com_fpvdroid_app_DvrInput_open(JNIEnv *env, jobject, jlong h, jobject surface,
                                                              jint width, jint height) {
  Session *s = session(h);
  if (!s->open(env, surface, width, height)) return false;
  std::lock_guard l(gate);
  if (!s->detached.load() && !active.load()) active.store(s);
  return true;
}
JNIEXPORT jint JNICALL Java_com_fpvdroid_app_DvrInput_run(JNIEnv *, jobject, jlong h) { return session(h)->run(); }
JNIEXPORT void JNICALL Java_com_fpvdroid_app_DvrInput_close(JNIEnv *, jobject, jlong h) { session(h)->close_surface(); }
JNIEXPORT void JNICALL Java_com_fpvdroid_app_DvrInput_calmThread(JNIEnv *env, jobject, jstring what) {
  // Asked once: what matters is what the threads this one starts (the codec's, the muxer's) take with them.
  const char *name = env->GetStringUTFChars(what, nullptr);
  kp::calm_thread(name ? name : "dvr");
  if (name) env->ReleaseStringUTFChars(what, name);
}
JNIEXPORT jint JNICALL Java_com_fpvdroid_app_DvrInput_dispose(JNIEnv *, jobject, jlong h) {
  std::unique_ptr<Session> s(session(h));  // detached, both workers have returned
  return static_cast<jint>(s->queue.dropped.load());
}
}
