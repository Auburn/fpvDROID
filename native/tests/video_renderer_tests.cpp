// The picture on the screen (render/video_renderer.h) on an actual ES 3 context, off screen: a strip drawn by itself
// (draw_band, front-buffer drawing) leaves what a whole draw would, and is refused where it would not; the picture and
// the NO SIGNAL card cross-faded; the picture's adjustments. Exit 77: no EGL here.
#include <EGL/egl.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>

#include "gl_tests.h"
#include "video_renderer.h"

namespace {
int failed = 0, checks = 0;
#define CHECK_IN(where, x) \
  (++checks, (x) ? void()  \
                 : (++failed, void(std::printf("%s:%d: %s: CHECK failed: %s\n", __FILE__, __LINE__, where, #x))))
#define CHECK(x) CHECK_IN("the renderer", x)

constexpr int W = 96, H = 72, kViewW = 480, kViewH = 216;  // the picture, and the screen it is drawn on
constexpr kp::Preview kPreview{{13, 131, 97, 73}, 9.5f};

// Where the picture is: on the whole screen, in the menu's preview, on its way there.
struct Placed {
  const char *name;
  kp::ViewOpts view;
  float inset;
};
const Placed kPlaced[] = {
    {"full size", {}, 0},
    {"goggles", {.stereo = true, .eye_shift = 0.02f, .offset_y = 0.03f}, 0},
    {"the preview", {}, 1},
    {"the preview, 16:9 cropped", {.aspect = 16.f / 9, .fit = kp::Fit::Crop}, 1},
    {"the preview, goggles", {.stereo = true, .eye_shift = 0.02f, .offset_y = 0.03f}, 1},
    {"half way", {}, 0.5f},
};
kp::Scene scene(const Placed &p, float gain = 1) {
  kp::Scene s;
  s.preview = kPreview, s.inset = p.inset, s.gain = gain;
  return s;
}

Bytes drawn(kp::VideoRenderer &r, const kp::ViewOpts &view, const kp::Scene &s) {
  Target t(kViewW, kViewH);
  r.draw(t.fbo, kViewW, kViewH, view, s);
  return t.read();
}

// One picture's strips drawn over another's: the screen is then as if the new one had been drawn whole, the preview's
// round corners and the OSD over it with it. And it is opaque: the compositor puts it over whatever is behind.
void strips_are_the_whole_picture(kp::VideoRenderer &r) {
  const Bytes before = noise(W, H, 1), after = noise(W, H, 2);
  const auto osd = std::make_shared<kp::PictureLayer>(W, H);
  osd->draw(8, 40, [](uint8_t *px, int lo, int hi) {
    for (int y = lo; y < hi; y++)
      for (int x = 0; x < W; x++)
        if (x / 3 % 3 == 0) std::fill_n(px + (size_t(y) * W + x) * 4, 4, 255);
  });
  for (const Placed &p : kPlaced)
    for (const bool layered : {false, true}) {
      const kp::Scene s = scene(p);
      r.set_layer(layered ? osd : nullptr);
      r.upload(before.data(), W, H);
      Target screen(kViewW, kViewH);
      r.draw(screen.fbo, kViewW, kViewH, p.view, s);
      const Bytes was = screen.read();
      for (int y = 0; y < H; y += 20) {
        const int end = std::min(y + 20, H);
        r.upload(after.data(), W, H, y, end);
        CHECK_IN(p.name, r.draw_band(screen.fbo, kViewW, kViewH, p.view, s, y, end));
      }
      const Bytes strips = screen.read(), whole = drawn(r, p.view, s);
      CHECK_IN(p.name, strips == whole);
      CHECK_IN(p.name, worst(strips, was) > 100);
      bool opaque = true;
      for (size_t i = 3; i < whole.size(); i += 4) opaque &= whole[i] == 255;
      CHECK_IN(p.name, opaque);
    }
  r.set_layer(nullptr);
}

// A strip is drawn only over the same view and scene, of the picture alone; refused, it draws nothing.
void a_strip_is_refused_over_anything_else(kp::VideoRenderer &r) {
  const Placed &full = kPlaced[0], &preview = kPlaced[2];
  const Bytes picture = noise(W, H, 3), other = noise(W, H, 4);
  Target screen(kViewW, kViewH), another(kViewW, kViewH);
  const auto refused = [&](const kp::ViewOpts &view, const kp::Scene &s, const Target &on, const kp::ViewOpts &had_view,
                           const kp::Scene &had, bool forget = false) {
    r.upload(picture.data(), W, H);
    r.draw(screen.fbo, kViewW, kViewH, had_view, had);
    if (forget) r.forget_drawn();
    const Bytes was = on.read();
    r.upload(other.data(), W, H);
    return !r.draw_band(on.fbo, kViewW, kViewH, view, s, 0, H) && on.read() == was;
  };
  for (const Placed *p : {&full, &preview}) {
    const kp::Scene s = scene(*p);
    CHECK_IN(p->name, !refused(p->view, s, screen, p->view, s));
    CHECK_IN(p->name, refused(p->view, s, screen, p->view, s, true));       // a new surface
    CHECK_IN(p->name, refused(p->view, s, another, p->view, s));            // another one
    CHECK_IN(p->name, refused(kPlaced[1].view, s, screen, p->view, s));     // the view changed
    CHECK_IN(p->name, refused(p->view, scene(kPlaced[5]), screen, p->view, s));  // the picture moved
    CHECK_IN(p->name, refused(p->view, scene(*p, 0.5f), screen, p->view, scene(*p, 0.5f)));  // over the card
  }
}

// Half way through a fade each pixel is half the picture and half the card, in the preview and with goggles too.
void a_fade_is_so_much_of_each(kp::VideoRenderer &r) {
  const Bytes picture = noise(W, H, 5);
  for (const Placed &p : kPlaced) {
    if (p.view.stereo && p.inset > 0) continue;  // (the two windows lie over each other)
    r.clear();
    const Bytes card = drawn(r, p.view, scene(p, 0));
    r.upload(picture.data(), W, H);
    const Bytes whole = drawn(r, p.view, scene(p)), half = drawn(r, p.view, scene(p, 0.5f));
    int off = 0;
    for (size_t i = 0; i < half.size(); i++) off = std::max(off, std::abs(2 * half[i] - whole[i] - card[i]));
    CHECK_IN(p.name, off <= 3);  // (three roundings)
    CHECK_IN(p.name, worst(card, whole) > 100);
  }
}

// The picture's adjustments (picture_adjust.h) as the shader draws them, at the picture's own size, against
// adjust_pixel() on each pixel and the four beside it: within a level or two of 255 (the GPU's own rounding, its
// pow()). The NO SIGNAL card, and what lies over the picture, are not adjusted.
void adjustments_are_drawn_as_set(kp::VideoRenderer &r) {
  const Bytes picture = noise(W, H, 3);
  const kp::PictureAdjust sets[] = {
      {.brightness = 0.4f, .contrast = -0.3f},
      {.saturation = 0.7f, .hue = -0.5f},
      {.gamma = 0.6f},
      {.brightness = -0.1f, .contrast = 0.3f, .saturation = -0.4f, .hue = 0.3f, .gamma = -0.5f, .sharpness = 0.8f},
  };
  const kp::ViewOpts one{.aspect = float(W) / H};
  const auto at = [&](int x, int y, int k) {
    return picture[(size_t(std::clamp(y, 0, H - 1)) * W + std::clamp(x, 0, W - 1)) * 4 + k] / 255.f;
  };
  r.upload(picture.data(), W, H);
  for (const kp::PictureAdjust &a : sets) {
    kp::Scene s;
    s.adjust = a;
    Target t(W, H);
    r.draw(t.fbo, W, H, one, s);
    const Bytes got = t.read();
    const kp::AdjustTerms terms = kp::adjust_terms(a);
    int off = 0;
    for (int y = 0; y < H; y++)
      for (int x = 0; x < W; x++) {
        kp::Rgb c, around;
        for (int k = 0; k < 3; k++)
          c[k] = at(x, y, k), around[k] = (at(x - 1, y, k) + at(x + 1, y, k) + at(x, y - 1, k) + at(x, y + 1, k)) / 4;
        const kp::Rgb want = kp::adjust_pixel(terms, c, around);
        const size_t o = (size_t(H - 1 - y) * W + x) * 4;  // (the framebuffer's bottom row first)
        for (int k = 0; k < 3; k++) off = std::max(off, std::abs(int(got[o + k]) - int(std::lround(want[k] * 255))));
      }
    CHECK_IN("adjusted", off <= 2);
  }
  // the card as it is, however the picture is set
  r.clear();
  kp::Scene plain, set;
  set.adjust = sets[3];
  CHECK_IN("the card", drawn(r, {}, plain) == drawn(r, {}, set));
  // the OSD over the picture as it is: a white pixel stays white at the darkest settings
  const auto osd = std::make_shared<kp::PictureLayer>(W, H);
  osd->draw(0, H, [](uint8_t *px, int lo, int hi) {
    for (int y = lo; y < hi; y++) std::fill_n(px + size_t(y) * W * 4, 4, 255);  // each row's first pixel
  });
  r.upload(picture.data(), W, H);
  r.set_layer(osd);
  kp::Scene dark;
  dark.adjust = {.brightness = -1, .contrast = -1};
  Target t(W, H);
  r.draw(t.fbo, W, H, one, dark);
  const Bytes got = t.read();
  bool white = true;
  for (int y = 0; y < H; y++) white &= got[size_t(y) * W * 4] == 255 && got[size_t(y) * W * 4 + 1] == 255;
  CHECK_IN("the OSD", white);
  r.set_layer(nullptr);
}
}  // namespace

int main() {
  EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  if (!eglInitialize(d, nullptr, nullptr)) return 77;
  const EGLint attrs[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
                          EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE};
  EGLConfig config;
  EGLint count;
  if (!eglChooseConfig(d, attrs, &config, 1, &count) || !count) return 77;
  const EGLint version[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE}, size[] = {EGL_WIDTH, 4, EGL_HEIGHT, 4, EGL_NONE};
  EGLSurface surface = eglCreatePbufferSurface(d, config, size);
  EGLContext context = eglCreateContext(d, config, EGL_NO_CONTEXT, version);
  if (surface == EGL_NO_SURFACE || context == EGL_NO_CONTEXT) return 77;
  if (!eglMakeCurrent(d, surface, surface, context)) return 77;
  {
    kp::VideoRenderer renderer;
    CHECK(renderer.init());
    strips_are_the_whole_picture(renderer);
    a_strip_is_refused_over_anything_else(renderer);
    a_fade_is_so_much_of_each(renderer);
    adjustments_are_drawn_as_set(renderer);
    renderer.destroy();
  }
  CHECK(glGetError() == GL_NO_ERROR);
  eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  eglDestroyContext(d, context);
  eglDestroySurface(d, surface);
  eglTerminate(d);
  std::printf("video_renderer: %d checks, %d failed\n", checks, failed);
  return failed ? 1 : 0;
}
