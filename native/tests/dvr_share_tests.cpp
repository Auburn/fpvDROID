// The picture on the GPU, shared by the screen's context and the encoder's (render/dvr_share.h), and what lies over it
// (PictureLayer: HDZero's OSD), laid on by each, with two real ES 3 contexts of one share group. Exit 77: no EGL here.
#include <EGL/egl.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>

#include "dvr_resample.h"
#include "dvr_share.h"
#include "layer_texture.h"
#include "video_renderer.h"

namespace {
int failed = 0, checks = 0;
#define CHECK(x) (++checks, (x) ? void() : (++failed, void(std::printf("%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #x))))
using Bytes = std::vector<uint8_t>;

Bytes noise(int w, int h, uint32_t seed) {
  Bytes b(size_t(w) * h * 4, 255);
  for (size_t i = 0; i < b.size(); i++)
    if (i % 4 != 3) seed = seed * 1664525u + 1013904223u, b[i] = uint8_t(seed >> 24);
  return b;
}

// A w x h target of the current context; read() its pixels, the framebuffer's bottom row first.
struct Target {
  Target(int w, int h) : w(w), h(h) {
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, w, h);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
  }
  ~Target() { glDeleteFramebuffers(1, &fbo), glDeleteTextures(1, &tex); }
  Bytes read() const {
    Bytes b(size_t(w) * h * 4);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, b.data());
    return b;
  }
  int w, h;
  GLuint tex = 0, fbo = 0;
};

Bytes pixels_of(GLuint texture, int w, int h) {
  GLuint fbo;
  glGenFramebuffers(1, &fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
  Bytes b(size_t(w) * h * 4);
  glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, b.data());
  glDeleteFramebuffers(1, &fbo);
  return b;
}

// Characters: opaque runs of hard-edged colours on lines [lo, hi), the rest clear.
void write_on(kp::PictureLayer &l, int lo, int hi, int shift) {
  l.draw(lo, hi, [&](uint8_t *px, int y0, int y1) {
    for (int y = y0; y < y1; y++)
      for (int x = 8; x < l.width - 8; x++)
        if ((x + shift) / 3 % 3 == 0) {
          uint8_t *p = px + (size_t(y) * l.width + x) * 4;
          p[0] = p[1] = p[2] = (x + y) % 2 ? 255 : 0, p[3] = 255;
        }
  });
}
void lay(const kp::PictureLayer &l, Bytes &picture) {
  uint64_t seen = 0;
  l.changes(seen, [&](int lo, int hi, const uint8_t *px) {
    for (size_t i = 0, n = size_t(hi - lo) * l.width; i < n; i++)
      if (px[i * 4 + 3]) std::copy_n(px + i * 4, 4, &picture[(size_t(lo) * l.width + i) * 4]);
  });
}
// A picture as a framebuffer gives it back: its last line first.
Bytes flipped(const Bytes &p, int w, int h) {
  Bytes f(p.size());
  for (int y = 0; y < h; y++) std::copy_n(&p[size_t(y) * w * 4], size_t(w) * 4, &f[size_t(h - 1 - y) * w * 4]);
  return f;
}
int worst(const Bytes &a, const Bytes &b) {
  int d = a.size() == b.size() ? 0 : 999;
  for (size_t i = 0; i < std::min(a.size(), b.size()); i++) d = std::max(d, std::abs(a[i] - b[i]));
  return d;
}
}  // namespace

int main(int argc, char **) {
  const bool verbose = argc > 1;
  EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  if (!eglInitialize(d, nullptr, nullptr)) return 77;
  const EGLint attrs[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
                          EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE};
  EGLConfig config;
  EGLint count;
  if (!eglChooseConfig(d, attrs, &config, 1, &count) || !count) return 77;
  const EGLint version[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE}, size[] = {EGL_WIDTH, 4, EGL_HEIGHT, 4, EGL_NONE};
  EGLSurface surface = eglCreatePbufferSurface(d, config, size);
  EGLContext screen = eglCreateContext(d, config, EGL_NO_CONTEXT, version),
             encoder = eglCreateContext(d, config, screen, version);
  if (surface == EGL_NO_SURFACE || screen == EGL_NO_CONTEXT || encoder == EGL_NO_CONTEXT) return 77;
  const auto use = [&](EGLContext c) { CHECK(eglMakeCurrent(d, surface, surface, c)); };

  constexpr int W = 96, H = 72;
  kp::VideoRenderer renderer;
  kp::DvrTextures shared;
  use(screen);
  CHECK(renderer.init());
  use(encoder);
  CHECK(shared.init(W, H));
  const auto put = [&](uint64_t id, int lo, int hi) {
    return shared.put({id, lo, hi},
                      [&](GLuint t, int w, int h, int a, int b) { return renderer.copy_lines(t, w, h, a, b); });
  };

  // Each picture as the encoder has it, the screen's texture taking it in strips with the next picture's first lines
  // over its top before its last ones come: the decoder's own, whole. What lies over it on the screen is not in it.
  const auto layer = std::make_shared<kp::PictureLayer>(W, H);
  write_on(*layer, 16, 40, 0);
  Bytes on_screen = noise(W, H, 999);
  const auto show = [&](const Bytes &from, int lo, int hi) {  // lines [lo, hi) of a picture come to the screen
    std::copy_n(from.begin() + size_t(lo) * W * 4, size_t(hi - lo) * W * 4, on_screen.begin() + size_t(lo) * W * 4);
    renderer.upload(on_screen.data(), W, H);
  };
  for (int i = 0; i < 16; i++) {
    const int kind = i % 4;
    const uint64_t id = i + 1;
    const Bytes own = noise(W, H, id), next = noise(W, H, id + 100);
    int missing_lo = 0, missing_hi = 0;
    use(screen);
    if (kind == 0) {  // a whole picture at once
      show(own, 0, H);
      renderer.set_layer(layer);
      Target t(W, H);
      renderer.draw(t.fbo, W, H, {}, {});
      CHECK(put(id, 0, H));
    } else if (kind == 1) {  // in strips, the next picture's first with its last: nothing is missing
      show(own, 0, 24);
      CHECK(!put(id, 0, 24));
      show(own, 24, 48);
      CHECK(!put(id, 24, 48));
      show(own, 48, H);
      show(next, 0, 16);
      CHECK(put(id, 48, H));
    } else if (kind == 2) {  // a screen most of a picture behind: the next came over lines not copied yet
      show(own, 0, 16);
      CHECK(!put(id, 0, 16));
      show(own, 16, H);
      show(next, 0, 40);
      CHECK(put(id, 40, H));
      missing_lo = 16, missing_hi = 40;
    } else {  // passed by: its last lines never came
      show(own, 0, 24);
      CHECK(!put(id, 0, 24));
    }
    use(encoder);
    const auto *slot = shared.find(id);
    CHECK((slot != nullptr) == (kind != 3));
    if (!slot) continue;
    CHECK(slot->missing_lo == missing_lo && slot->missing_hi == missing_hi);
    glWaitSync(slot->fence, 0, GL_TIMEOUT_IGNORED);
    glBindTexture(GL_TEXTURE_2D, slot->texture);
    if (missing_hi)
      glTexSubImage2D(GL_TEXTURE_2D, 0, 0, missing_lo, W, missing_hi - missing_lo, GL_RGBA, GL_UNSIGNED_BYTE,
                      own.data() + size_t(missing_lo) * W * 4);
    CHECK(pixels_of(slot->texture, W, H) == own);
    shared.passed(id);
    shared.release(slot);
    glFinish();
  }
  // An encoder that is behind: four pictures wait in their textures unharmed, a fifth is not copied; nor is one it
  // has passed, or another size's.
  use(screen);
  for (uint64_t id = 20; id <= 24; id++) {
    renderer.upload(noise(W, H, id).data(), W, H);
    CHECK(put(id, 0, H) == (id < 24));
  }
  use(encoder);
  for (uint64_t id = 20; id < 24; id++) {
    const auto *slot = shared.find(id);
    CHECK(slot != nullptr);
    if (!slot) continue;
    glWaitSync(slot->fence, 0, GL_TIMEOUT_IGNORED);
    CHECK(pixels_of(slot->texture, W, H) == noise(W, H, id));
    shared.passed(id);
    shared.release(slot);
  }
  glFinish();
  CHECK(!shared.find(24));
  use(screen);
  CHECK(!put(22, 0, H));
  // The encoder is told to look when a picture comes whole, and when one never will (it does not wait for that one):
  // lines of a later picture came.
  CHECK(put(25, 0, 24) && !shared.may_come(24));  // (24 had no texture)
  CHECK(!put(25, 24, 48) && shared.may_come(25));
  CHECK(put(26, 0, 24) && !shared.may_come(25) && shared.may_come(26));
  CHECK(!put(26, 24, 48));
  renderer.upload(noise(W, H / 2, 1).data(), W, H / 2);
  put(27, 0, H);
  use(encoder);
  CHECK(!shared.find(27));

  // The screen's count of the lines (ShownRows) and the textures together: pictures in strips of 8 lines, the screen
  // looking after a strip now and then (always; mostly; seldom: a picture or more behind), the encoder a picture or
  // two after the decoder. Every picture the encoder takes from a texture is the decoder's own once the lines named
  // missing are sent; a screen that keeps up leaves none missing, one mostly there few.
  {
    use(encoder);
    kp::DvrTextures both;
    CHECK(both.init(W, H));
    kp::ShownRows rows;
    uint32_t seed = 7;
    const auto chance = [&](int percent) { return int((seed = seed * 1664525u + 1013904223u) >> 16) % 100 < percent; };
    struct Kept {
      uint64_t id;
      Bytes own;
    };
    std::vector<Kept> kept;
    int n = 0;
    for (const int looks : {100, 60, 12}) {
      int from_screen = 0, patched = 0, whole = 0, lines = 0;
      for (int picture = 0; picture < 60; picture++) {
        const Bytes own = noise(W, H, 1000 + n++);
        for (int lo = 0; lo < H; lo += 8) {
          std::copy_n(own.begin() + size_t(lo) * W * 4, size_t(8) * W * 4, on_screen.begin() + size_t(lo) * W * 4);
          if (const uint64_t id = rows.post(lo, lo + 8, H)) kept.push_back({id, own});
          if (chance(looks)) {
            const kp::ShownCopies c = rows.take();
            use(screen);
            renderer.upload(on_screen.data(), W, H);
            for (int i = 0; i < c.count; i++)
              both.put(c.lines[i], [&](GLuint t, int w, int h, int a, int b) { return renderer.copy_lines(t, w, h, a, b); });
          }
          while (!kept.empty() && (kept.size() > 2 || chance(25))) {
            use(encoder);
            const Kept &k = kept.front();
            const auto *slot = both.find(k.id);
            if (!slot && both.may_come(k.id) && kept.size() <= 2) break;  // (waits for the screen)
            both.passed(k.id);
            if (slot) {
              glWaitSync(slot->fence, 0, GL_TIMEOUT_IGNORED);
              glBindTexture(GL_TEXTURE_2D, slot->texture);
              const int m = slot->missing_hi - slot->missing_lo;
              if (m)
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, slot->missing_lo, W, m, GL_RGBA, GL_UNSIGNED_BYTE,
                                k.own.data() + size_t(slot->missing_lo) * W * 4);
              CHECK(pixels_of(slot->texture, W, H) == k.own);
              ++(m ? patched : from_screen), lines += m;
              both.release(slot);
              glFinish();
            } else {
              whole++;
            }
            kept.erase(kept.begin());
          }
        }
      }
      if (verbose)
        std::printf("screen looks after %d %% of strips: %d pictures from its copies, %d with lines sent (%d lines), "
                    "%d sent whole\n", looks, from_screen, patched, lines, whole);
      CHECK(from_screen + patched + whole >= 55);
      if (looks == 100) CHECK(from_screen >= 55 && !patched && !whole);
      if (looks == 60) CHECK(from_screen >= 50 && whole <= 2);
      if (looks == 12) CHECK(from_screen + patched >= 20);
    }
    use(encoder);
    both.destroy();
    use(screen);
  }

  // What lies over the picture, laid on by the GPU, against the same characters written into the picture's own pixels,
  // as they change a few lines at a time. On the screen at the picture's own size: the same; enlarged: the same where
  // no character is near. In the clip at the picture's width: the same; resized: the picture's own resize where no
  // character is, and the characters where they are. Without the layer asked for, none of it.
  kp::LayerTexture in_clip;
  for (int step = 0; step < 4; step++) {
    if (step) write_on(*layer, 8 * step, 8 * step + 12, step);
    const Bytes own = noise(W, H, 50 + step);
    Bytes laid = own;
    lay(*layer, laid);
    use(encoder);
    for (const int out_w : {W, W * 4 / 3}) {
      Bytes got[3];  // the layer on the GPU; in the pixels; not asked for
      for (int k = 0; k < 3; k++) {
        Target t(out_w, H);
        kp::DvrResample r;
        CHECK(r.init(W, 0, out_w, H));
        CHECK(in_clip.bind(layer, kp::DvrResample::kLayerUnit));
        GLuint tex;
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, W, H);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, (k == 1 ? laid : own).data());
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
        r.draw(k == 0);
        got[k] = t.read();
        r.destroy();
        glDeleteTextures(1, &tex);
      }
      const size_t clear_rows = size_t(out_w) * 4 * 20;  // the picture's last 20 lines (the framebuffer's first)
      CHECK(std::equal(got[0].begin(), got[0].begin() + clear_rows, got[2].begin()));
      CHECK(worst(got[0], got[2]) > 100);  // the characters are there
      if (out_w == W) CHECK(got[0] == got[1] && got[2] == flipped(own, W, H));
    }
    use(screen);
    for (const int zoom : {1, 2}) {
      Bytes got[2];
      for (int k = 0; k < 2; k++) {
        Target t(W * zoom, H * zoom);
        renderer.upload((k ? laid : own).data(), W, H);
        renderer.set_layer(k ? nullptr : layer);
        renderer.draw(t.fbo, W * zoom, H * zoom, {}, {});
        got[k] = t.read();
      }
      if (zoom == 1) CHECK(worst(got[0], got[1]) <= 1);
      CHECK(std::equal(got[0].begin(), got[0].begin() + size_t(W) * zoom * 4 * 20 * zoom, got[1].begin()));
      CHECK(worst(got[0], flipped(own, W, H)) > 100 || zoom != 1);
    }
  }
  // a layer of another size than the picture is not the picture's: left out
  renderer.upload(noise(W, H / 2, 3).data(), W, H / 2);
  {
    Target a(W, H / 2), b(W, H / 2);
    renderer.set_layer(layer);
    renderer.draw(a.fbo, W, H / 2, {}, {});
    renderer.set_layer(nullptr);
    renderer.draw(b.fbo, W, H / 2, {}, {});
    CHECK(a.read() == b.read());
  }
  use(encoder);
  in_clip.destroy();
  use(screen);
  CHECK(glGetError() == GL_NO_ERROR);
  use(encoder);
  shared.destroy();
  use(screen);
  renderer.destroy();
  CHECK(glGetError() == GL_NO_ERROR);
  eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  eglDestroyContext(d, encoder);
  eglDestroyContext(d, screen);
  eglDestroySurface(d, surface);
  eglTerminate(d);
  std::printf("dvr_share: %d checks, %d failed\n", checks, failed);
  return failed ? 1 : 0;
}
