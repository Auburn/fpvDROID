// fpvDROID desktop: the menu's rasteriser. What Dear ImGui asks to have drawn (ImDrawData) is drawn here on the CPU into
// an image as large as the window: R G B A, the colour already multiplied by the alpha, clear where the menu is not. The
// same pixels on every system and every GPU, and none of the GPU's time; the display (display/display.h) only lays the
// image over the picture.
//
// Each frame is compared with the one before, tile by tile, by what would be drawn there: only the tiles that differ are
// drawn again, and handed on. A menu nobody touches costs a look at its shapes, all at once, and nothing more.
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

#include "display/layout.h"

struct ImDrawData;
struct ImDrawList;
struct ImTextureData;

namespace kp::desk {

class Raster {
public:
  // The image becomes what `data` says, width x height pixels (ImGui's own pixels: no scale between the two). Returns
  // the parts of it that were drawn again: none, if nothing changed; all of it with a new size. Good until the next call.
  // ImGui's textures (its glyphs) are created, updated and let go of here, as its renderers do. A page's own picture has to
  // be one of them too (ImGui::RegisterUserTexture): a texture given by a bare number is drawn as plain white.
  const std::vector<RectI> &draw(ImDrawData &data, int width, int height);
  // The next draw() draws everything.
  void forget() { _whole = true; }

  const uint8_t *pixels() const { return reinterpret_cast<const uint8_t *>(_px.data()); }
  int width() const { return _w; }
  int height() const { return _h; }
  size_t stride() const { return static_cast<size_t>(_w) * 4; }

  // The tiles the frames are compared by. Wider than high: text runs that way.
  static constexpr int kTileW = 64, kTileH = 32;

private:
  // Triangles that hang together (a rounded box, a line's worth of a graph), or a few glyphs side by side: what a tile is
  // compared by, and what is passed over whole where it does not touch what is drawn again.
  struct Piece {
    const ImDrawList *list;
    const ImTextureData *tex;
    uint32_t vtx, idx, count;  // the command's first vertex; the first index, and how many
    RectI box;                 // where it may draw: its bounds within its clip rectangle
    RectI clip;
  };

  void take_textures(ImDrawData &data);
  bool same_as_before(const ImDrawData &data);
  void collect(ImDrawData &data);
  void mark(const Piece &p, uint64_t hash);
  void find_changed();
  void draw_piece(const Piece &p, const RectI &in);

  int _w = 0, _h = 0, _cols = 0, _rows = 0;
  bool _whole = true;
  std::vector<uint32_t> _px;
  std::vector<uint64_t> _tiles, _tiles_before;  // what each tile shows, as a hash of all that is drawn on it, in order
  std::vector<uint8_t> _stale;                  // ... and whether the glyphs in it were made anew under the same place
  std::vector<Piece> _pieces;
  std::vector<RectI> _changed;
  struct Fresh {
    const ImTextureData *tex;
    float u0, v0, u1, v1;
  };
  std::vector<Fresh> _fresh;  // the parts of the textures that were written for this frame
  std::vector<uint8_t> _before;  // the last frame's shapes, as they came
  size_t _before_bytes = 0;
};

}  // namespace kp::desk
