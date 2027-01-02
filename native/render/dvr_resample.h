// The DVR's resize across: the decoder's samples a line to the width that makes the clip's pixels square, so
// every player and editor shows the picture's shape without reading an aspect from the file. The lines stay as
// they are (they are the camera's own); across, the analog line is resampled with Lanczos-3, stretched when the
// clip is narrower (no aliasing). Measured on a strong NTSC recording through x265 at 5 Mb/s, seen full screen:
// 0.7 dB below the decoder's own raster with its aspect in the file; a plain GL_LINEAR blit lost 1.9 dB.
// A width that stays as it is is copied, sample by sample. What lies over the picture (PictureLayer: HDZero's OSD) is
// laid on after the resize, stretched as far (its hard edges would ring in the Lanczos kernel).
// The picture's adjustments (picture_adjust_gl.h) as the screen has them, before the layer. Sharpened, the detail is
// the input's at the column nearest the output pixel (the sample less the mean of the four beside it), added to the
// resized pixel: five more fetches, where sharpening the resize's every tap would take forty.
// The weights depend on the output column only: worked out once on the CPU, looked up by the shader.
#pragma once
#include <GLES3/gl3.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

#include "gl_program.h"
#include "layer_texture.h"
#include "picture_adjust_gl.h"

namespace kp {

struct DvrResampleTaps {
  static constexpr int kTaps = 8;
  int first = 0;  // the input column of weight[0]; columns past an edge read the edge's
  std::array<float, kTaps> weight{};
};

// One entry an output column. Empty unless 3/4 <= out_w / in_w (the kernel then fits in kTaps) and out_w <= 4 in_w.
inline std::vector<DvrResampleTaps> dvr_resample_taps(int in_w, int out_w) {
  if (in_w < 1 || out_w < 1 || out_w * 4 < in_w * 3 || out_w > in_w * 4) return {};
  const double scale = double(in_w) / out_w, stretch = std::max(scale, 1.0), support = 3 * stretch;
  const auto lanczos3 = [](double x) {
    if (x == 0) return 1.0;
    if (std::abs(x) >= 3) return 0.0;
    const double px = 3.14159265358979323846 * x;
    return 3 * std::sin(px) * std::sin(px / 3) / (px * px);
  };
  std::vector<DvrResampleTaps> taps(out_w);
  for (int o = 0; o < out_w; ++o) {
    const double centre = (o + 0.5) * scale - 0.5;  // pixel centres line up at both edges
    auto &t = taps[o];
    t.first = static_cast<int>(std::floor(centre - support)) + 1;
    std::array<double, DvrResampleTaps::kTaps> w{};
    double sum = 0;
    for (int k = 0; k < DvrResampleTaps::kTaps; ++k) sum += w[k] = lanczos3((t.first + k - centre) / stretch);
    for (int k = 0; k < DvrResampleTaps::kTaps; ++k) t.weight[k] = static_cast<float>(w[k] / sum);
  }
  return taps;
}

// A GLES 3 context's draw of the picture bound to GL_TEXTURE_2D on unit 0 (in_w samples a row) into the current
// draw framebuffer, out_w x out_h: the picture's rows first_row .. first_row + out_h - 1, its first at the top.
// layered: with the layer that LayerTexture has bound on unit kLayerUnit laid over the whole picture.
class DvrResample {
public:
  static constexpr int kLayerUnit = 2;
  bool init(int in_w, int first_row, int out_w, int out_h) {
    const auto taps = dvr_resample_taps(in_w, out_w);
    if (taps.empty() || first_row < 0 || out_h < 1) return false;
    _out_w = out_w;
    _out_h = out_h;
    // Three rows of RGBA32F texels a column: weights 0-3, weights 4-7, the first column (whole numbers, exact).
    std::vector<float> table(size_t(out_w) * 3 * 4);
    for (int o = 0; o < out_w; ++o) {
      for (int k = 0; k < DvrResampleTaps::kTaps; ++k) table[size_t(k / 4) * out_w * 4 + o * 4 + k % 4] = taps[o].weight[k];
      table[size_t(2) * out_w * 4 + o * 4] = static_cast<float>(taps[o].first);
    }
    glGenTextures(1, &_taps);
    glBindTexture(GL_TEXTURE_2D, _taps);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA32F, out_w, 3);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, out_w, 3, GL_RGBA, GL_FLOAT, table.data());
    glBindTexture(GL_TEXTURE_2D, 0);
    const std::string fragment = std::string(kFragmentHead) + kAdjustGlsl + kFragment;
    for (const bool layered : {false, true}) {
      const GLuint p = _programs[layered] = gl_program(kVertex, kDefines[in_w != out_w][layered], fragment.c_str());
      if (!p) return false;
      _adjust[layered].find(p);
      glUseProgram(p);
      glUniform1i(glGetUniformLocation(p, "picture"), 0);
      glUniform1i(glGetUniformLocation(p, "taps"), 1);
      glUniform1i(glGetUniformLocation(p, "layer"), kLayerUnit);
      glUniform1f(glGetUniformLocation(p, "across"), float(in_w) / float(out_w));
      glUniform1i(glGetUniformLocation(p, "last_column"), in_w - 1);
      glUniform1i(glGetUniformLocation(p, "top_row"), first_row + out_h - 1);
    }
    return glGetError() == GL_NO_ERROR;
  }

  // adjust: the picture's adjustments (none by default)
  void draw(bool layered = false, const AdjustTerms &adjust = {}) const {
    glUseProgram(_programs[layered]);
    _adjust[layered].set(adjust);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, _taps);
    glActiveTexture(GL_TEXTURE0);  // the picture's unit, where the caller binds it
    glViewport(0, 0, _out_w, _out_h);
    glDrawArrays(GL_TRIANGLES, 0, 3);
  }

  void destroy() {
    for (GLuint &p : _programs) {
      if (p) glDeleteProgram(p);
      p = 0;
    }
    if (_taps) glDeleteTextures(1, &_taps);
    _taps = 0;
  }

private:
  // One triangle over the whole surface.
  static constexpr const char *kVertex = R"(
void main() {
  gl_Position = vec4(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0, 0.0, 1.0);
})";
  // [resampled][layered]
  static constexpr const char *kDefines[2][2] = {{"", "#define LAYERED\n"},
                                                 {"#define RESAMPLED\n", "#define RESAMPLED\n#define LAYERED\n"}};
  static constexpr const char *kFragmentHead = R"(
precision highp float;
precision highp int;
)";
  static constexpr const char *kFragment = R"(
uniform highp sampler2D picture;
uniform highp sampler2D taps;
uniform int last_column;
uniform int top_row;
out vec4 colour;
uniform float across;           // the picture's samples to one of the clip's pixels
#ifdef LAYERED
uniform highp sampler2D layer;  // over the whole picture, each pixel clear (0, 0, 0, 0) or opaque
#endif
void main() {
  ivec2 o = ivec2(gl_FragCoord.xy);
  int row = top_row - o.y;  // GL's rows count up from the bottom
#ifdef RESAMPLED
  vec4 a = texelFetch(taps, ivec2(o.x, 0), 0);
  vec4 b = texelFetch(taps, ivec2(o.x, 1), 0);
  int first = int(texelFetch(taps, ivec2(o.x, 2), 0).x);
  float w[8] = float[8](a.x, a.y, a.z, a.w, b.x, b.y, b.z, b.w);
  vec3 sum = vec3(0.0);
  for (int k = 0; k < 8; ++k) sum += w[k] * texelFetch(picture, ivec2(clamp(first + k, 0, last_column), row), 0).rgb;
  vec3 c = sum;
#else
  vec3 c = texelFetch(picture, ivec2(o.x, row), 0).rgb;
#endif
  vec3 around = c;
  if (adj_on != 0 && adj_sharpen > 0.0) {
#ifdef RESAMPLED
    int x = clamp(int(floor((float(o.x) + 0.5) * across)), 0, last_column);
#else
    int x = o.x;
#endif
    int last_row = textureSize(picture, 0).y - 1;
    vec3 at = texelFetch(picture, ivec2(x, row), 0).rgb;
    vec3 mean = 0.25 * (texelFetch(picture, ivec2(max(x - 1, 0), row), 0).rgb +
                        texelFetch(picture, ivec2(min(x + 1, last_column), row), 0).rgb +
                        texelFetch(picture, ivec2(x, max(row - 1, 0)), 0).rgb +
                        texelFetch(picture, ivec2(x, min(row + 1, last_row)), 0).rgb);
    around = c - (at - mean);  // adjust() adds adj_sharpen * (c - around): the input's detail
  }
  c = adjust(c, around);
#ifdef LAYERED
  vec4 l = texture(layer, vec2((float(o.x) + 0.5) * across, float(row) + 0.5) / vec2(textureSize(picture, 0)));
  c = c * (1.0 - l.a) + l.rgb;
#endif
  colour = vec4(c, 1.0);
})";

  std::array<GLuint, 2> _programs{};  // without a layer, with one
  std::array<AdjustUniforms, 2> _adjust{};
  GLuint _taps = 0;
  int _out_w = 0, _out_h = 0;
};
}  // namespace kp
