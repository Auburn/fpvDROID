// A video decoder's picture (fpvOS), drawn on the GPU from the decoder's own buffers into a texture, the renderer's
// (VideoRenderer::external_texture): from there it is laid out, drawn and overlaid like any other picture. One
// picture, or one that came in strips, each a decoder's own buffer, stacked top to bottom. On the screen's thread,
// with its context current.
#pragma once
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <media/NdkImage.h>

#include <algorithm>
#include <cstdint>

#include "gl_program.h"
#include "video_renderer.h"

namespace kp {

// The images of one picture, top to bottom, with `overlap` rows of each shared with the next. They are whoever holds
// this one's: drop() gives them back.
struct DecodedPicture {
  static constexpr int kMost = 4;
  AImage *image[kMost] = {};
  int n = 0, overlap = 0;
  void drop() {
    for (int k = 0; k < n; k++) AImage_delete(image[k]);
    n = 0;
  }
};

class DecoderPicture {
public:
  // The picture into the renderer's texture, at the picture's own size. Returns assembled height (>0) on success, 0 on failure.
  int draw(VideoRenderer &renderer, const DecodedPicture &p) {
    static const auto client = reinterpret_cast<PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC>(
        eglGetProcAddress("eglGetNativeClientBufferANDROID"));
    static const auto create = reinterpret_cast<PFNEGLCREATEIMAGEKHRPROC>(eglGetProcAddress("eglCreateImageKHR"));
    static const auto destroy_image =
        reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(eglGetProcAddress("eglDestroyImageKHR"));
    static const auto target =
        reinterpret_cast<PFNGLEGLIMAGETARGETTEXTURE2DOESPROC>(eglGetProcAddress("glEGLImageTargetTexture2DOES"));
    constexpr int kMost = DecodedPicture::kMost;
    if (p.n < 1 || p.n > kMost || !client || !create || !destroy_image || !target || !init()) return 0;

    AHardwareBuffer *buffer[kMost] = {};
    float crop[kMost][4] = {}, end[4] = {1, 1, 1, 1};
    int width = 0, total = 0;
    for (int k = 0; k < p.n; k++) {
      if (AImage_getHardwareBuffer(p.image[k], &buffer[k]) != AMEDIA_OK || !buffer[k]) return 0;
      AHardwareBuffer_Desc d{};
      AHardwareBuffer_describe(buffer[k], &d);
      AImageCropRect r{};
      AImage_getCropRect(p.image[k], &r);
      if (r.right <= r.left || r.bottom <= r.top) r = {0, 0, int32_t(d.width), int32_t(d.height)};
      // (the rows a strip shares with its neighbour are left to the other one)
      const int top = k ? p.overlap : 0, bottom = k + 1 < p.n ? p.overlap : 0;
      const int rows = r.bottom - r.top - top - bottom;
      if (rows <= 0 || !d.width || !d.height) return 0;
      crop[k][0] = float(r.left) / d.width, crop[k][1] = float(r.top + top) / d.height;
      crop[k][2] = float(r.right - r.left) / d.width, crop[k][3] = float(rows) / d.height;
      width = r.right - r.left, total += rows;
      end[k] = float(total);
    }
    for (int k = 0; k < p.n; k++) end[k] /= float(total);

    const EGLDisplay dpy = eglGetCurrentDisplay();
    const EGLint attrs[] = {EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
    EGLImageKHR image[kMost] = {};
    for (int k = 0; k < p.n; k++) {
      image[k] = create(dpy, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID, client(buffer[k]), attrs);
      if (image[k] != EGL_NO_IMAGE_KHR) continue;
      while (k--) destroy_image(dpy, image[k]);
      return 0;
    }
    const unsigned into = renderer.external_texture(width, total);
    if (into) {
      glBindFramebuffer(GL_FRAMEBUFFER, _fbo);
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, into, 0);
      glViewport(0, 0, width, total);
      glDisable(GL_BLEND);
      glDisable(GL_SCISSOR_TEST);
      glUseProgram(_program);
      glBindVertexArray(0);
      for (int k = 0; k < p.n; k++) {
        glActiveTexture(GL_TEXTURE0 + k);
        glBindTexture(GL_TEXTURE_EXTERNAL_OES, _tex[k]);
        target(GL_TEXTURE_EXTERNAL_OES, static_cast<GLeglImageOES>(image[k]));
      }
      glUniform4fv(_u_crop, p.n, &crop[0][0]);
      glUniform4fv(_u_end, 1, end);
      glUniform1i(_u_strips, p.n);
      glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
      glActiveTexture(GL_TEXTURE0);
      glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
    for (int k = 0; k < p.n; k++) destroy_image(dpy, image[k]);
    return into ? total : 0;
  }

  void destroy(bool context_alive) {
    if (context_alive && _program) {
      glDeleteProgram(_program);
      glDeleteTextures(DecodedPicture::kMost, _tex);
      glDeleteFramebuffers(1, &_fbo);
    }
    _program = _fbo = 0;
    std::fill(std::begin(_tex), std::end(_tex), 0u);
  }

private:
  bool init() {
    if (_program) return true;
    static const char *const vs = R"(
out vec2 v_uv;
void main() {
  v_uv = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1));  // row 0 of the texture: the picture's top
  gl_Position = vec4(v_uv * 2.0 - 1.0, 0.0, 1.0);
}
)";
    static const char *const fs = R"(precision highp float;
in vec2 v_uv;
uniform samplerExternalOES u_tex, u_tex1, u_tex2, u_tex3;
uniform vec4 u_crop[4];   // offset, size: of each strip's buffer
uniform vec4 u_end;       // how far down the picture each strip reaches
uniform int u_strips;
out vec4 o_col;
void main() {
  int k = 0;
  if (u_strips > 1 && v_uv.y >= u_end.x) k = 1;
  if (u_strips > 2 && v_uv.y >= u_end.y) k = 2;
  if (u_strips > 3 && v_uv.y >= u_end.z) k = 3;
  float from = k == 0 ? 0.0 : u_end[k - 1];
  float y = u_strips > 1 ? (v_uv.y - from) / (u_end[k] - from) : v_uv.y;
  vec2 uv = u_crop[k].xy + vec2(v_uv.x, y) * u_crop[k].zw;
  // (a sampler cannot be picked by a number that varies, so each by name)
  vec3 c = k == 0 ? texture(u_tex, uv).rgb : k == 1 ? texture(u_tex1, uv).rgb
         : k == 2 ? texture(u_tex2, uv).rgb : texture(u_tex3, uv).rgb;
  o_col = vec4(c, 1.0);
}
)";
    _program = gl_program(vs, "#extension GL_OES_EGL_image_external_essl3 : require\n", fs);
    if (!_program) return false;
    _u_crop = glGetUniformLocation(_program, "u_crop");
    _u_end = glGetUniformLocation(_program, "u_end");
    _u_strips = glGetUniformLocation(_program, "u_strips");
    glUseProgram(_program);  // each strip's picture from a texture unit of its own
    static const char *const names[] = {"u_tex", "u_tex1", "u_tex2", "u_tex3"};
    for (int k = 0; k < DecodedPicture::kMost; k++) glUniform1i(glGetUniformLocation(_program, names[k]), k);
    glGenTextures(DecodedPicture::kMost, _tex);
    for (unsigned t : _tex) {
      glBindTexture(GL_TEXTURE_EXTERNAL_OES, t);
      glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    glGenFramebuffers(1, &_fbo);
    return true;
  }

  unsigned _program = 0, _fbo = 0, _tex[DecodedPicture::kMost] = {};
  int _u_crop = -1, _u_end = -1, _u_strips = -1;
};

}  // namespace kp
