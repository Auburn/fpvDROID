// fpvDROID desktop: the pictures the decoders make, by the names the radio's status has for them. See state.h.
#include "state.h"

namespace kp::desk {

// In VideoStd's order. Analog: 720 samples a line by PictureWindow::frame_lines, and its fields a second, each of which
// is drawn as a picture. HDZero: native/dsp/hdz/mode.h.
const VideoStdInfo &info(VideoStd s) {
  static constexpr VideoStdInfo kInfo[] = {
      {"NTSC", false, 720, 484, 60},          {"PAL", false, 720, 576, 50},
      {"HDZero 720p60", true, 960, 720, 60},  {"HDZero 540p90", true, 720, 536, 90},
      {"HDZero 540p60", true, 720, 536, 60},  {"HDZero 1080p30", true, 1440, 1080, 30},
  };
  static_assert(std::size(kInfo) == static_cast<size_t>(VideoStd::Hdz1080p30) + 1);
  return kInfo[static_cast<int>(s)];
}

std::optional<VideoStd> video_std_named(const std::string &std) {
  // two of HDZero's modes of one raster and rate go by names of their own
  if (std == "HDZero 960x720p60") return VideoStd::Hdz720p60;
  if (std == "HDZero 540p90 crop") return VideoStd::Hdz540p90;
  for (int i = 0; i <= static_cast<int>(VideoStd::Hdz1080p30); i++)
    if (std == info(static_cast<VideoStd>(i)).title) return static_cast<VideoStd>(i);
  return std::nullopt;
}

}  // namespace kp::desk
