// fpvDROID desktop: an image as a PNG file: for screenshots, and to look at what a test drew.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace kp::desk {

// `channels` 3: R G B X, the fourth byte left out. 4: R G B A with the colour multiplied by the alpha, as the menu's image
// is: the file has it as PNG wants it, not multiplied.
std::vector<uint8_t> png(const uint8_t *px, int width, int height, size_t stride, int channels);
bool write_png(const std::string &path, const uint8_t *px, int width, int height, size_t stride, int channels);

// The menu's image over one colour (or over a picture of the same size, R G B X): what is seen of it on the screen.
std::vector<uint8_t> over_colour(const uint8_t *rgba, int width, int height, size_t stride, uint32_t rgb);
std::vector<uint8_t> over_picture(const uint8_t *rgba, int width, int height, size_t stride, const uint8_t *rgbx,
                                  size_t rgbx_stride);

}  // namespace kp::desk
