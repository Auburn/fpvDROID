// fpvDROID desktop: the font HDZero's OSD is drawn with, the goggles' own (android/app/src/main/assets/osd/BTFL_000.bmp,
// from hdzero-goggle: MIT). It is in the program itself (shell/embed.cmake), as the bitmap file it is.
#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace kp::desk {

extern const unsigned char kOsdFont[];
extern const size_t kOsdFontBytes;

struct Bitmap {
  int width = 0, height = 0;
  std::vector<uint32_t> argb;  // 0xAARRGGBB, all of it opaque, line 0 at the top: as Radio::set_osd_font takes it
};
// A Windows bitmap file of 24 or 32 bits a pixel, not compressed. None: it is another kind, or not all there.
std::optional<Bitmap> read_bmp(const uint8_t *file, size_t bytes);

}  // namespace kp::desk
