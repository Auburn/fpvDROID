// fpvDROID desktop, Linux: what is on the window, drawn with OpenGL ES 3 by one shader in one pass, each pixel once
// (display.h Composition; reference.cpp says what each pixel is to be). Nothing is read back and nothing blended, so
// any part of it can be drawn on its own, over whatever the buffer had there.
//
// All of it with the context current. No EGL here.
#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include "display.h"
#include "layer_texture.h"
#include "picture_adjust_gl.h"

namespace kp::desk {

class Painter {
public:
  bool init(std::string &why);
  void destroy(bool context_alive);  // context_alive false: the GL objects went with it

  // Display's, one for one
  void picture(const uint8_t *rgbx, int width, int height, int y0, int y1);
  void layer(std::shared_ptr<const PictureLayer> l) { _layer = std::move(l); }
  void card(const uint8_t *rgbx, int width, int height);
  void ui(const uint8_t *rgba, int width, int height, size_t stride, const RectI *changed, int n);

  // c into framebuffer `target` of width x height pixels, only what is in the n rectangles of `parts`.
  void draw(unsigned target, int width, int height, const Composition &c, const RectI *parts, int n);

private:
  struct Image {
    GLuint tex = 0;
    int width = 0, height = 0;
    bool any() const { return tex != 0; }
    bool sized(int w, int h);  // bound, and of this size. True: it is new, and nothing is in it yet
  };
  struct Uniforms {
    GLint height, clip, picture, card, levels, cubic, over;
  } _at{};
  AdjustUniforms _adjust;
  GLuint _program = 0;
  Image _picture, _card, _ui;
  std::shared_ptr<const PictureLayer> _layer;
  LayerTexture _layer_tex;
};

}  // namespace kp::desk
