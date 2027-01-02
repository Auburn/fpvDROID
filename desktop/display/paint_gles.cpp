// fpvDROID desktop, Linux: see paint_gles.h.
#include "paint_gles.h"

#include <algorithm>
#include <cmath>
#include <string>

#include "gl_program.h"

namespace kp::desk {

namespace {

enum Unit { kPicture, kLayer, kCard, kUi };  // the textures' units

// One triangle that holds the window: the scissor cuts out what is wanted of it.
const char *kVertex = R"(
void main() {
  gl_Position = vec4(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0, 0.0, 1.0);
}
)";

// reference.cpp's rules. The filter is native/render/video_renderer.cpp's: Catmull-Rom from 5 fetches, each pair of
// inner weights sharing a linear one, without the four corners. The picture's adjustments are the phone's
// (native/render/picture_adjust_gl.h, which goes between the two parts).
const char *kFragmentHead = R"(
precision highp float;
precision highp int;
)";
const char *kFragment = R"(
uniform sampler2D u_picture_tex, u_layer_tex, u_card_tex, u_ui_tex;
uniform float u_height;   // of the framebuffer, whose lines count from the bottom
uniform vec4 u_clip;      // x0 y0 x1 y1, like all below from the window's top left
uniform vec4 u_picture, u_card;  // x y width height
uniform vec2 u_levels;    // how much of the picture, of the card
uniform ivec2 u_cubic;    // the filter for the picture, for the card
uniform ivec2 u_over;     // is there a layer over the picture, the menu over everything
out vec4 o_col;
bool within(vec2 p, vec2 lo, vec2 hi) { return all(greaterThanEqual(p, lo)) && all(lessThan(p, hi)); }
vec3 image(sampler2D tex, int cubic, vec2 uv) {
  if (cubic == 0) return textureLod(tex, uv, 0.0).rgb;
  vec2 size = vec2(textureSize(tex, 0));
  vec2 pos = uv * size;
  vec2 p1 = floor(pos - 0.5) + 0.5;
  vec2 f = pos - p1;
  vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
  vec2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
  vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
  vec2 w3 = f * f * (-0.5 + 0.5 * f);
  vec2 w12 = w1 + w2;
  vec2 t0 = (p1 - 1.0) / size;
  vec2 t3 = (p1 + 2.0) / size;
  vec2 t12 = (p1 + w2 / w12) / size;
  float up = w12.x * w0.y, left = w0.x * w12.y, mid = w12.x * w12.y, right = w3.x * w12.y, down = w12.x * w3.y;
  vec3 c = textureLod(tex, vec2(t12.x, t0.y), 0.0).rgb * up
         + textureLod(tex, vec2(t0.x, t12.y), 0.0).rgb * left
         + textureLod(tex, vec2(t12.x, t12.y), 0.0).rgb * mid
         + textureLod(tex, vec2(t3.x, t12.y), 0.0).rgb * right
         + textureLod(tex, vec2(t12.x, t3.y), 0.0).rgb * down;
  return clamp(c / (up + left + mid + right + down), 0.0, 1.0);
}
void main() {
  vec2 p = vec2(gl_FragCoord.x, u_height - gl_FragCoord.y);
  vec3 c = vec3(0.0);
  if (within(p, u_clip.xy, u_clip.zw)) {
    if (u_levels.y > 0.0 && within(p, u_card.xy, u_card.xy + u_card.zw))
      c = image(u_card_tex, u_cubic.y, (p - u_card.xy) / u_card.zw) * u_levels.y;
    if (u_levels.x > 0.0 && within(p, u_picture.xy, u_picture.xy + u_picture.zw)) {
      vec2 uv = (p - u_picture.xy) / u_picture.zw;
      vec3 s = image(u_picture_tex, u_cubic.x, uv);
      vec3 around = s;
      if (adj_on != 0 && adj_sharpen > 0.0) {
        vec2 t = 1.0 / vec2(textureSize(u_picture_tex, 0));
        around = 0.25 * (textureLod(u_picture_tex, uv - vec2(t.x, 0.0), 0.0).rgb +
                         textureLod(u_picture_tex, uv + vec2(t.x, 0.0), 0.0).rgb +
                         textureLod(u_picture_tex, uv - vec2(0.0, t.y), 0.0).rgb +
                         textureLod(u_picture_tex, uv + vec2(0.0, t.y), 0.0).rgb);
      }
      s = adjust(s, around);
      if (u_over.x != 0) {
        vec4 l = textureLod(u_layer_tex, uv, 0.0);
        s = s * (1.0 - l.a) + l.rgb;
      }
      c += s * u_levels.x;
    }
  }
  if (u_over.y != 0) {
    ivec2 at = ivec2(p);
    if (all(lessThan(at, textureSize(u_ui_tex, 0)))) {
      vec4 m = texelFetch(u_ui_tex, at, 0);
      c = c * (1.0 - m.a) + m.rgb;
    }
  }
  o_col = vec4(c, 1.0);
}
)";

// Lines [y0, y1) and columns [x0, x1) of an image to the texture that is bound.
void send(const uint8_t *px, size_t stride, const RectI &r) {
  glPixelStorei(GL_UNPACK_ROW_LENGTH, static_cast<GLint>(stride / 4));
  glTexSubImage2D(GL_TEXTURE_2D, 0, r.x0, r.y0, r.width(), r.height(), GL_RGBA, GL_UNSIGNED_BYTE,
                  px + r.y0 * stride + static_cast<size_t>(r.x0) * 4);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);  // as the layer's upload (layer_texture.h) has it
}

}  // namespace

bool Painter::init(std::string &why) {
  const std::string fragment = std::string(kFragmentHead) + kAdjustGlsl + kFragment;
  _program = gl_program(kVertex, "", fragment.c_str());
  if (!_program) return why = "the shader did not build (the log says why)", false;
  _adjust.find(_program);
  const auto at = [this](const char *name) { return glGetUniformLocation(_program, name); };
  _at = {at("u_height"), at("u_clip"), at("u_picture"), at("u_card"), at("u_levels"), at("u_cubic"), at("u_over")};
  glUseProgram(_program);
  glUniform1i(at("u_picture_tex"), kPicture);
  glUniform1i(at("u_layer_tex"), kLayer);
  glUniform1i(at("u_card_tex"), kCard);
  glUniform1i(at("u_ui_tex"), kUi);
  return true;
}

void Painter::destroy(bool context_alive) {
  _layer_tex.destroy(context_alive);
  for (Image *i : {&_picture, &_card, &_ui}) {
    if (i->tex && context_alive) glDeleteTextures(1, &i->tex);
    *i = {};
  }
  if (_program && context_alive) glDeleteProgram(_program);
  _program = 0;
}

bool Painter::Image::sized(int w, int h) {
  glActiveTexture(GL_TEXTURE0);
  if (tex && w == width && h == height) {
    glBindTexture(GL_TEXTURE_2D, tex);
    return false;
  }
  if (tex) glDeleteTextures(1, &tex);
  glGenTextures(1, &tex);
  glBindTexture(GL_TEXTURE_2D, tex);
  glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, w, h);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  width = w, height = h;
  return true;
}

void Painter::picture(const uint8_t *rgbx, int width, int height, int y0, int y1) {
  if (!rgbx || width <= 0 || height <= 0) return;
  if (_picture.sized(width, height)) y0 = 0, y1 = height;
  const RectI r = RectI{0, y0, width, y1}.cut({0, 0, width, height});
  if (!r.empty()) send(rgbx, static_cast<size_t>(width) * 4, r);
}

void Painter::card(const uint8_t *rgbx, int width, int height) {
  if (!rgbx || width <= 0 || height <= 0) return;
  _card.sized(width, height);
  send(rgbx, static_cast<size_t>(width) * 4, {0, 0, width, height});
}

void Painter::ui(const uint8_t *rgba, int width, int height, size_t stride, const RectI *changed, int n) {
  if (!rgba || width <= 0 || height <= 0) return;
  const RectI all{0, 0, width, height};
  if (_ui.sized(width, height)) return send(rgba, stride, all);
  for (int i = 0; i < n; i++)
    if (const RectI r = changed[i].cut(all); !r.empty()) send(rgba, stride, r);
}

void Painter::draw(unsigned target, int width, int height, const Composition &c, const RectI *parts, int n) {
  const bool layer = _layer_tex.bind(_layer, kLayer);
  const auto bind = [](Unit unit, const Image &i) {
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_2D, i.tex);
  };
  bind(kPicture, _picture), bind(kCard, _card), bind(kUi, _ui);

  const float gain = _picture.any() ? std::clamp(c.gain, 0.f, 1.f) : 0.f;
  const auto cubic = [](const Image &i, const Rect &r) { return r.w >= i.width || r.h >= i.height; };
  const Rect &p = c.picture, &k = c.card, &s = c.clip;
  glUseProgram(_program);
  glUniform1f(_at.height, static_cast<float>(height));
  glUniform4f(_at.clip, std::round(s.x), std::round(s.y), std::round(s.x + s.w), std::round(s.y + s.h));
  glUniform4f(_at.picture, p.x, p.y, p.w, p.h);
  glUniform4f(_at.card, k.x, k.y, k.w, k.h);
  glUniform2f(_at.levels, gain * std::clamp(c.bright, 0.f, 1.f), _card.any() ? 1 - gain : 0.f);
  glUniform2i(_at.cubic, cubic(_picture, p), cubic(_card, k));
  glUniform2i(_at.over, layer, c.ui && _ui.any());
  _adjust.set(adjust_terms(c.adjust));

  glBindFramebuffer(GL_FRAMEBUFFER, target);
  glViewport(0, 0, width, height);
  glDisable(GL_BLEND);
  glDisable(GL_DITHER);
  glDisable(GL_DEPTH_TEST);
  glEnable(GL_SCISSOR_TEST);
  for (int i = 0; i < n; i++) {
    const RectI r = parts[i].cut({0, 0, width, height});
    if (r.empty()) continue;
    glScissor(r.x0, height - r.y1, r.width(), r.height());
    glDrawArrays(GL_TRIANGLES, 0, 3);
  }
}

}  // namespace kp::desk
