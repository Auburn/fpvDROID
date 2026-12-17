// A PictureLayer (dsp/picture_layer.h) as a texture of one GL context: made when the layer is another one, and then
// only the lines that changed are sent.
#pragma once
#include <GLES3/gl3.h>

#include <memory>
#include <utility>

#include "picture_layer.h"

namespace kp {

class LayerTexture {
public:
  // On the context's thread: `layer`'s texture bound on texture unit `unit`, up to date; unit 0 is the active one
  // after. False: there is no layer.
  bool bind(const std::shared_ptr<const PictureLayer> &layer, int unit) {
    if (!layer) return false;
    glActiveTexture(GL_TEXTURE0 + unit);
    if (layer != _layer) {
      if (!_tex || !_layer || _layer->width != layer->width || _layer->height != layer->height) {
        if (_tex) glDeleteTextures(1, &_tex);
        glGenTextures(1, &_tex);
        glBindTexture(GL_TEXTURE_2D, _tex);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, layer->width, layer->height);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      }
      _layer = layer;
      _seen = 0;
    }
    glBindTexture(GL_TEXTURE_2D, _tex);
    layer->changes(_seen, [&](int lo, int hi, const uint8_t *px) {
      glTexSubImage2D(GL_TEXTURE_2D, 0, 0, lo, layer->width, hi - lo, GL_RGBA, GL_UNSIGNED_BYTE, px);
    });
    glActiveTexture(GL_TEXTURE0);
    return true;
  }
  // context_alive: else the texture went with it
  void destroy(bool context_alive = true) {
    if (_tex && context_alive) glDeleteTextures(1, &_tex);
    _tex = 0;
    _layer.reset();
    _seen = 0;
  }

private:
  GLuint _tex = 0;
  std::shared_ptr<const PictureLayer> _layer;
  uint64_t _seen = 0;
};

}  // namespace kp
