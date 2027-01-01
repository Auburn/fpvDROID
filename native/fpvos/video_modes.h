// SPDX-License-Identifier: GPL-2.0-or-later
//
// fpvOS video modes (16:9 and 4:3) and capability-based synthesis when an air unit does not list modes=.
// Aligned with OpenOFDM/tinkerglass-mod-fpvos (include/fpvos_video.h) and kestrel-gnd.
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "../ar8030/osd.h"

namespace fpvos {

enum class VideoNeed { All, Listed, Fps50, P720_90, P864_120, P864_144, P1080_120 };

struct VideoMode {
  const char *label;
  uint16_t width, height;
  uint8_t ask_fps;  // fps sent in command 0x08
  uint8_t out_fps;  // actual fps delivered (e.g. 1080p 100 asks 120)
  VideoNeed need;
};

inline constexpr VideoMode kVideoModes[] = {
    {"720p 50", 1280, 720, 50, 50, VideoNeed::Fps50},
    {"720p 60", 1280, 720, 60, 60, VideoNeed::All},
    {"720p 90", 1280, 720, 90, 90, VideoNeed::P720_90},
    {"720p 100", 1280, 720, 120, 100, VideoNeed::All},
    {"864p 120", 1536, 864, 120, 120, VideoNeed::P864_120},
    {"864p 144", 1536, 864, 144, 144, VideoNeed::P864_144},
    {"1080p 50", 1920, 1080, 50, 50, VideoNeed::Fps50},
    {"1080p 60", 1920, 1080, 60, 60, VideoNeed::All},
    {"1080p 100", 1920, 1080, 120, 100, VideoNeed::All},
    {"1080p 120", 1856, 1044, 120, 120, VideoNeed::P1080_120},
    {"4:3 720p 50", 960, 720, 50, 50, VideoNeed::Listed},
    {"4:3 720p 60", 960, 720, 60, 60, VideoNeed::Listed},
    {"4:3 720p 90", 960, 720, 90, 90, VideoNeed::Listed},
    {"4:3 720p 100", 960, 720, 100, 100, VideoNeed::Listed},
    {"4:3 720p 120", 960, 720, 120, 120, VideoNeed::Listed},
    {"4:3 864p 120", 1152, 864, 120, 120, VideoNeed::Listed},
    {"4:3 1080p 50", 1408, 1056, 50, 50, VideoNeed::Listed},
    {"4:3 1080p 60", 1408, 1056, 60, 60, VideoNeed::Listed},
    {"4:3 1080p 100", 1408, 1056, 100, 100, VideoNeed::Listed},
    {"4:3 1080p 120", 1408, 1056, 120, 120, VideoNeed::Listed},
};
inline constexpr int kVideoModeCount = int(sizeof kVideoModes / sizeof kVideoModes[0]);

// Build a comma-separated list of modes ("1920x1080@60,...") for the UI from AirReport:
// uses modes= and 4x3= when listed; otherwise synthesizes from standard modes + feature flags.
inline std::string video_modes_string(const ar8030::AirReport &r) {
  if (r.videos_listed) {
    if (r.modes4x3.empty()) return r.modes;
    if (r.modes.empty()) return r.modes4x3;
    return r.modes + "," + r.modes4x3;
  }
  if (!r.infos && !r.versions) return {};
  std::string out;
  const auto append = [&](const VideoMode &m) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "%ux%u@%u", unsigned(m.width), unsigned(m.height), unsigned(m.ask_fps));
    if (!out.empty()) out += ',';
    out += buf;
  };
  for (const auto &m : kVideoModes) {
    bool ok = false;
    switch (m.need) {
      case VideoNeed::All: ok = true; break;
      case VideoNeed::Listed: ok = false; break;
      case VideoNeed::Fps50: ok = (r.video_keys & ar8030::kVid50fps) != 0; break;
      case VideoNeed::P720_90: ok = (r.video_keys & ar8030::kVid720p90) != 0; break;
      case VideoNeed::P864_120: ok = r.p864; break;
      case VideoNeed::P864_144: ok = (r.video_keys & ar8030::kVid864p144) != 0; break;
      case VideoNeed::P1080_120: ok = (r.video_keys & ar8030::kVid1080p120) != 0; break;
    }
    if (ok) append(m);
  }
  if (!r.modes4x3.empty()) {
    if (!out.empty()) out += ',';
    out += r.modes4x3;
  }
  return out;
}

}  // namespace fpvos
