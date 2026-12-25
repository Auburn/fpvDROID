// What the tests that draw on a GPU share (dvr_share_tests.cpp, video_renderer_tests.cpp): pictures as bytes, 4 a pixel,
// and a target to draw them into. With an ES 3 context current.
#pragma once
#include <GLES3/gl3.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <vector>

using Bytes = std::vector<uint8_t>;

inline Bytes noise(int w, int h, uint32_t seed) {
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

// The most any byte of a differs from b's.
inline int worst(const Bytes &a, const Bytes &b) {
  int d = a.size() == b.size() ? 0 : 999;
  for (size_t i = 0; i < std::min(a.size(), b.size()); i++) d = std::max(d, std::abs(a[i] - b[i]));
  return d;
}
