// The pictures the screen has put on the GPU, for the DVR: copied on the GPU to textures the encoder's context reads
// (DvrTextures), so that a clip's pictures are not uploaded a second time.
#pragma once
#include <EGL/egl.h>
#include <GLES3/gl3.h>

#include <algorithm>
#include <array>
#include <cstdint>

#include "shown_picture.h"

namespace kp {
class VideoRenderer;

// Implemented by the DVR (jni/dvr.cpp), called on the screen's thread. Its EGL context from now on (EGL_NO_CONTEXT:
// it is going away) ...
void dvr_screen_context(EGLContext context);
// ... and, after a present, the lines of pictures to copy out of the renderer's texture (ShownRows::take). Nothing
// without a clip; never waits.
void dvr_presented(VideoRenderer &renderer, const ShownCopies &copies);

// A few textures between two contexts of one share group, a picture in each: the screen's context copies a picture's
// lines into its texture as they come (with low latency the next picture's first strips are in the screen's texture
// before the last of this one's: no moment has one picture whole there), and the encoder's reads the texture once the
// picture is whole and gives it back. Fences order the GPU's work both ways; the screen's side only asks them and
// goes without a texture when none is free. The caller holds a lock around every call but init() and destroy().
class DvrTextures {
public:
  struct Slot {
    GLuint texture = 0;
    uint64_t id = 0;     // the picture it holds or is taking (0: free)
    int next = 0;        // its lines [0, next) are settled: copied, or among the missing
    int missing_lo = 0, missing_hi = 0;  // lines the screen no longer had: the encoder sends them itself
    bool whole = false;  // every line is settled: the encoder's to read
    GLsync fence = nullptr;  // the last work on the texture, the screen's or the encoder's
  };

  // The encoder's context.
  bool init(int width, int height) {
    _width = width, _height = height;
    for (auto &s : _slots) {
      glGenTextures(1, &s.texture);
      glBindTexture(GL_TEXTURE_2D, s.texture);
      glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, width, height);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);  // read texel by texel (dvr_resample.h)
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    glFinish();  // the textures exist for the other context too
    return glGetError() == GL_NO_ERROR;
  }

  // The screen's context: lines of a picture into the picture's texture (taken with the first of them, if one is
  // free). copy(texture, width, height, lo, hi). True: the encoder has something to look at (the picture is whole, or
  // one before it never will be).
  template <class Copy>
  bool put(const ShownLines &l, Copy &&copy) {
    if (!l.id || l.lo < 0 || l.lo >= l.hi || l.hi > _height) return false;
    // pictures come in order: lines of a later one mean no more of this one will come
    const bool left_behind = l.id > _seen && _seen > _whole;
    _seen = std::max(_seen, l.id);
    if (l.id <= _done) return left_behind;
    Slot *s = nullptr;
    for (auto &x : _slots)
      if (x.id == l.id && !x.whole) s = &x;
    if (!s && !(s = free_slot(l.id))) return left_behind;
    if (l.lo > s->next) {  // lines in between were not copied; one stretch is kept (a second widens it)
      if (s->missing_lo == s->missing_hi) s->missing_lo = s->next;
      s->missing_hi = l.lo;
    }
    if (!copy(s->texture, _width, _height, l.lo, l.hi)) {
      s->id = 0;
      return left_behind;
    }
    s->next = l.hi;
    if (l.hi < _height) return left_behind;
    s->fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    glFlush();  // or the other context could wait for a fence never sent
    if (!s->fence) {
      s->id = 0;
      return left_behind;
    }
    s->whole = true;
    _whole = l.id;
    return true;
  }

  // The encoder's context: picture `id`, if the screen's copy of it is whole. Those before it are not asked for any
  // more.
  const Slot *find(uint64_t id) {
    if (!id) return nullptr;
    passed(id - 1);
    for (auto &s : _slots)
      if (s.id && s.id < id) s.id = 0, s.whole = false;
    for (const auto &s : _slots)
      if (s.id == id && s.whole) return &s;
    return nullptr;
  }
  // The screen may yet finish its copy of picture `id`: no later picture's lines have come to it.
  bool may_come(uint64_t id) const { return id >= _seen; }
  // No picture up to `id` is asked for any more: the screen need not copy them.
  void passed(uint64_t id) { _done = std::max(_done, id); }
  // The encoder's context, after its draw from the texture.
  void release(const Slot *slot) {
    Slot &s = _slots[slot - _slots.data()];
    glDeleteSync(s.fence);
    s.fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    glFlush();
    s.id = 0;
    s.whole = false;
  }

  void destroy() {
    for (auto &s : _slots) {
      if (s.fence) glDeleteSync(s.fence);
      if (s.texture) glDeleteTextures(1, &s.texture);
      s = {};
    }
  }

private:
  // A texture for picture `id`: one given back, or one whose picture was left unfinished. Not one the GPU still works
  // on for the encoder.
  Slot *free_slot(uint64_t id) {
    for (auto &s : _slots) {
      if (!s.texture || (s.id && (s.whole || s.id > id))) continue;
      if (s.fence) {
        const GLenum r = glClientWaitSync(s.fence, 0, 0);
        if (r != GL_ALREADY_SIGNALED && r != GL_CONDITION_SATISFIED) continue;
        glDeleteSync(s.fence);
        s.fence = nullptr;
      }
      s.id = id;
      s.next = s.missing_lo = s.missing_hi = 0;
      s.whole = false;
      return &s;
    }
    return nullptr;
  }

  int _width = 0, _height = 0;
  uint64_t _done = 0;   // the encoder asks for none up to this one
  uint64_t _seen = 0;   // the newest picture lines of which came (put)
  uint64_t _whole = 0;  // the newest one made whole here
  // one being filled, one whole and waiting, one the encoder draws from, and one to spare
  std::array<Slot, 4> _slots{};
};
}  // namespace kp
