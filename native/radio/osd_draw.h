// fpvDROID radio: HDZero's OSD (the flight controller's characters, from the VTX's data link: dsp/hdz/datalink.h)
// drawn as a layer over the picture, of its size (dsp/picture_layer.h), so that it is wherever the picture is on
// screen: fitted, cropped, side by side for goggles, in the menu's preview. It is not in the picture: the DVR records
// it or leaves it out.
//
// Laid out as the HDZero goggles lay it out (hdzero-goggle src/core/osd.c, as kepyur's OsdView does): the 50 x 18 grid
// at (20, 40) of a 1280 x 720 screen, in glyphs of 24 x 36 px (any other grid, 53 x 20, centred). That screen is as
// tall as the picture but wider (16:9 against the picture's 4:3), so here it is squeezed to the picture's width
// (3/4: glyphs 18 px wide) and its rows stay where the goggles have them. A picture shown at 16:9 (the View tab's
// Wide) is stretched by just as much, which gives the characters their shape back.
//
// The font is the goggles' Betaflight font (BTFL_000.bmp: 16 x 32 glyphs of 24 x 36, the second 256 the font's second
// page; grey 7f7f7f is transparent), handed over by the app (Engine.setOsdFont). With no font nothing is drawn.
#pragma once
#include <cstdint>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include "datalink.h"
#include "picture_layer.h"

namespace kp {

class OsdPainter {
public:
  static constexpr int kGlyphW = 24, kGlyphH = 36, kGlyphsAcross = 16, kGlyphs = 512;
  // The font as 0xAARRGGBB pixels (as Android's Bitmap.getPixels gives them), w x h: at least 16 x 32 glyphs. Any
  // thread. False: too small (nothing is drawn).
  bool set_font(const uint32_t *argb, int w, int h);
  // Another number with each font (0: none)
  unsigned font_serial() const;
  // The lines of a picture h lines high that the OSD's row r is drawn on: [first, second)
  static std::pair<int, int> row_lines(const hdz::Osd &osd, int h, int r);
  // Into a w x h picture of RGBX bytes (HDZero's 960 x 720): the screen in osd. Only cells that are not empty are
  // touched, and of those only the glyph's pixels that are not transparent change (the others are written back as
  // they were: the picture must be the caller's alone while this runs).
  void draw(const hdz::Osd &osd, uint8_t *rgbx, int w, int h) const { draw(osd, rgbx, w, h, 0, h); }
  // ... into its lines y0 <= y < y1 only (a strip of a picture that comes in strips)
  void draw(const hdz::Osd &osd, uint8_t *rgbx, int w, int h, int y0, int y1) const;

private:
  // One glyph's pixels: 0 transparent, else 0xff000000 | B << 16 | G << 8 | R (the picture's byte order)
  struct Font {
    std::vector<uint32_t> px;  // kGlyphs x kGlyphH x kGlyphW
  };
  mutable std::mutex _m;  // _font itself (set_font against draw)
  std::shared_ptr<const Font> _font;
  unsigned _font_serial = 0;
};

// The OSD as the layer over a watch's pictures, kept as the data link has it: only the rows that changed are drawn
// again. The decode thread's, which it never holds up: a row is left for the next call while the screen or the DVR is
// taking the layer's lines (PictureLayer::draw).
class OsdLayer {
public:
  // The layer for pictures of w x h, brought up to osd; null: nothing to draw with (no font), or no OSD yet.
  std::shared_ptr<const PictureLayer> update(const OsdPainter &painter, const hdz::Osd &osd, int w, int h);

private:
  std::shared_ptr<PictureLayer> _layer;  // another one for another size, grid or font
  hdz::Osd _drawn;                       // the grid and the rows that are on it
  unsigned _font = 0;
};

}  // namespace kp
