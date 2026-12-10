// Block decoder: picture stream (one byte per cell) -> DCT coefficients -> frame. Port of spike/thumb.py.
#pragma once
#include <cstddef>
#include <cstdint>

#include "mode.h"

namespace hdz {

// One unit of 62 cells -> the stream bits of its two luma blocks (22 cells) and its chroma halves (Cb = cells
// 44-52, Cr = 53-61): per block the sign bits cell by cell (I then Q), then the inner/outer bits the same way.
void unit_bits(const uint8_t *cells, uint8_t luma[2][88], uint8_t chroma[2][36]);

// 88 / 36 stream bits (0 or 1) -> 64 DCT coefficients in zigzag order: exact integers, the luma's first 32 and the
// colour's first 16, 0 where not sent. (thumb.luma_coefficients / chroma_coefficients for the means only: the other
// values are as the goggles draw them, blocks.cpp luma.)
void luma_coefficients(const uint8_t bits[88], int32_t out[64]);
void chroma_coefficients(const uint8_t bits[36], int32_t out[64]);

// The goggles' levels: they show a block's brightness Y (thumb's: 128 + the inverse DCT, its mean coded about 128) as
// LUMA_GAIN x Y + LUMA_LIFT, the colour differences as they are. Measured against a goggles' DVR of frames the phone
// also had off the air (2026-12-10, docs/development.md "HDZero block format"): a straight line from the DVR's black,
// which is Y = -23, to its white, Y = 208 (forward, reverse and quantile fits agree to 0.01 in the gain, 0.1 in the
// lift; the colour's gain is 1.00-1.04). Drawn at thumb's levels, Y from -23 to 0 was all black and the rest 25 levels
// darker than the goggles show it.
constexpr float LUMA_GAIN = 1.105f, LUMA_LIFT = 25.5f;

// One frame's picture stream (n_cells bytes, sending order), in units of mode.unit.cells() cells (1080p30's blocks are
// smaller: mode.h) -> mode.w x mode.h x 4 bytes R, G, B, 255: thumb.rgb, but for the values of the coefficients
// (blocks.cpp luma), the goggles' levels (LUMA_GAIN) and the colour at each pixel's place (Dct d2). Cells past n_cells
// decode as zero bits.
// prof (optional): seconds spent in the blocks (parse + inverse DCT) and in the colour conversion are added to it.
struct Profile;
void decode_frame(const Mode &mode, const uint8_t *cells, size_t n_cells, uint8_t *rgbx, Profile *prof = nullptr);
// The same for picture rows row0 <= r < row1 only (8 lines each, mode.rows in a frame). Rows do not depend on each
// other: threads may decode different rows of one frame at the same time.
void decode_rows(const Mode &mode, const uint8_t *cells, size_t n_cells, uint8_t *rgbx, int row0, int row1,
                 Profile *prof = nullptr);

}  // namespace hdz
