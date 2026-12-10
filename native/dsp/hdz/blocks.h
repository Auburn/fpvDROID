// Block decoder: picture stream (one byte per cell) -> DCT coefficients -> frame. Port of spike/thumb.py.
#pragma once
#include <cstddef>
#include <cstdint>

#include "mode.h"

namespace hdz {

// One unit of 62 cells -> the stream bits of its two luma blocks (22 cells) and its chroma halves (Cb = cells
// 44-52, Cr = 53-61): per block the sign bits cell by cell (I then Q), then the inner/outer bits the same way.
void unit_bits(const uint8_t *cells, uint8_t luma[2][88], uint8_t chroma[2][36]);

// 88 / 36 stream bits (0 or 1) -> 64 DCT coefficients in zigzag order, thumb.luma_coefficients /
// chroma_coefficients with half = 0: exact integers, 0 where not sent or not read. (The luma's 8 to 31 are on this
// decoder's step, not thumb's: blocks.cpp HIGH_STEP.)
void luma_coefficients(const uint8_t bits[88], int32_t out[64]);
void chroma_coefficients(const uint8_t bits[36], int32_t out[64]);

// Hiding what was received badly. Every block is coded alone and the picture has no error correction, so a wrong bit
// spoils one block of one frame and nothing else: a block decoded from cells the radio was unsure of flashes for a
// frame. With a Hide, decode_rows leaves such a block's 8 x 8 pixels as they are instead (the picture before, as the
// caller's buffer holds it). A block is hidden when its cells and its unit's colour cells (the colour covers both of
// a unit's blocks) are expected to hold more than `limit` wrong sign bits (each cell's doubt, frontend.h cell_doubt;
// cells past the end of the stream count as the least sure), for at most kHideFrames frames in a row: then it is shown
// whatever its cells, so that no part of the picture stands still for long. Measured on the app's recordings
// (docs/development.md, HDZero, "Hiding blocks received badly"): the sign bits' errors are those that show, and the
// symbol's own noise the measure of them that hides the most flashes for the blocks it hides.
constexpr int kHideFrames = 2;
constexpr int kHideLimit = 512;  // 0.5 wrong sign bits expected (in 1/1024 of a bit)
struct Hide {
  // Per 8 x 8 block of the picture, from rgbx's first (mode.w / 8 a row of 8 lines): frames in a row it has been kept.
  // Every one set to kHideFrames for a picture with nothing before it (a new one, or of another mode): none is kept.
  uint8_t *held;
  int limit = kHideLimit;
};

// One frame's picture stream (n_cells bytes, sending order), in units of mode.unit.cells() cells (1080p30's blocks are
// smaller: mode.h) -> mode.w x mode.h x 4 bytes R, G, B, 255: thumb.rgb, but for the two things done the way that
// looks best (blocks.cpp: HIGH_STEP, and the colour at each pixel's place, Dct d2). Cells past n_cells decode as zero
// bits.
// prof (optional): seconds spent in the blocks (parse + inverse DCT) and in the colour conversion are added to it.
// hide (optional): blocks received badly keep the pixels rgbx has there (Hide).
struct Profile;
void decode_frame(const Mode &mode, const uint8_t *cells, size_t n_cells, uint8_t *rgbx, Profile *prof = nullptr,
                  const Hide *hide = nullptr);
// The same for picture rows row0 <= r < row1 only (8 lines each, mode.rows in a frame). Rows do not depend on each
// other: threads may decode different rows of one frame at the same time.
void decode_rows(const Mode &mode, const uint8_t *cells, size_t n_cells, uint8_t *rgbx, int row0, int row1,
                 Profile *prof = nullptr, const Hide *hide = nullptr);

}  // namespace hdz
