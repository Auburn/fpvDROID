// SPDX-License-Identifier: GPL-2.0-or-later
//
// The commands a ground sends an fpvOS air unit, by name: "power100", "width5", "ev-10", "res1920x1080x120". Numbers
// and payload sizes: kestrel-gnd (radio/ar8030_sky.hpp) and the goggles' own messages. Only messages of 18 bytes or
// less here; 0x10 (the full settings) is made by settings_command. Not here: 0x46 (camera lock) and 0x0F (record),
// whose bytes are not known.
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace kp::reply {

struct Command {
  int code = -1;
  std::vector<uint8_t> payload;
};

// The settings command a ground sends at each link-up (0x10, 59 bytes): the stock frame's fixed values, with the
// camera's own settings as it reported them (ar8030::AirReport::settings, the same places), the time and the power.
// Frame and places as bkleiner/tinkerglass-mod-fpvos describes them.
inline Command settings_command(const uint8_t reported[49], uint32_t unix_s, uint32_t unix_us, int power_mw) {
  std::vector<uint8_t> p(59, 0);
  static constexpr uint8_t kStock[][2] = {{28, 3},  {29, 3},  {30, 1},  {38, 5},  {39, 5},  {41, 5},    {42, 1},
                                          {48, 1},  {49, 3},  {50, 16}, {52, 7},  {53, 21}, {54, 2},    {55, 48}};
  for (const auto &s : kStock) p[s[0]] = s[1];
  for (int i = 9; i <= 27; i++) p[size_t(i)] = reported[i];  // ev .. the two video modes
  for (int i : {35, 44, 47}) p[size_t(i)] = reported[i];     // noise reduction, flicker, strategy and contrast
  for (int i = 0; i < 4; i++) p[size_t(1 + i)] = uint8_t(unix_s >> 8 * i), p[size_t(5 + i)] = uint8_t(unix_us >> 8 * i);
  p[45] = uint8_t(power_mw), p[46] = uint8_t(power_mw >> 8);
  return {0x10, p};
}

// False: no such command, or its number is out of range. The two that destroy something (format the card, reset the
// settings) are only named with "-confirmed" after them.
inline bool command_of(const std::string &name, Command &out) {
  const auto bytes = [](uint32_t v, int n) {
    std::vector<uint8_t> p;
    for (int i = 0; i < n; i++) p.push_back(uint8_t(v >> 8 * i));
    return p;
  };
  if (name == "format-confirmed") return out = {0x0C, {}}, true;
  if (name == "reset-confirmed") return out = {0x1E, bytes(0, 4)}, true;
  if (name.rfind("res", 0) == 0) {
    unsigned w = 0, h = 0, fps = 0;
    char after = 0;
    if (std::sscanf(name.c_str() + 3, "%ux%ux%u%c", &w, &h, &fps, &after) != 3 || !w || w > 0xFFFF || !h ||
        h > 0xFFFF || !fps || fps > 255)
      return false;
    out = {0x08, bytes(w | h << 16, 4)};
    out.payload.insert(out.payload.begin(), 0);  // channel 0: the video sent down
    out.payload.push_back(uint8_t(fps));
    return true;
  }
  struct Kind {
    const char *name;
    int code, size;
    long low, high;
  };
  static const Kind kinds[] = {
      {"scene", 0x01, 4, 0, 255},       {"ev", 0x02, 4, -30, 30},        {"sat", 0x03, 4, 0, 255},
      {"sharp", 0x04, 4, 0, 255},       {"awb", 0x05, 4, -1, 20000},     {"angle", 0x06, 4, 0, 360},
      {"ratio", 0x07, 4, 0, 255},       {"recloop", 0x0B, 4, 0, 1},      {"dnr", 0x1B, 4, 0, 5},
      {"idr", 0x20, 1, 1, 1},           {"power", 0x22, 2, 1, 4001},     {"standby", 0x23, 1, 0, 255},
      {"width", 0x24, 1, 0, 5},         {"strategy", 0x25, 1, 0, 255},   {"delay", 0x26, 1, 0, 255},
      {"contrast", 0x27, 4, 0, 255},    {"maxrate", 0x40, 4, 0, 100000}, {"maxbw", 0x41, 1, 0, 40},
      {"logs", 0x42, 1, 0, 1},          {"maxexp", 0x43, 4, 0, 100000},  {"strips", 0x44, 1, 1, 16},
      {"flicker", 0x45, 1, 0, 60},      {"list", 0x29, 4, 2000, 7000},   {"move", 0x21, 6, 2000, 7000},
      {"hop", 0x21, 6, 2000, 7000}};
  // Multi-channel list: "list5740,5770,5805,5839" (up to 4 frequencies in MHz -> u32 LE kHz each).
  if (name.rfind("list", 0) == 0 && name.find(',') != std::string::npos) {
    std::vector<uint8_t> pay;
    const char *p = name.c_str() + 4;
    int count = 0;
    while (*p && count < 4) {
      char *end = nullptr;
      const long v = std::strtol(p, &end, 10);
      if (end == p || v < 2000 || v > 7000) return false;
      const std::vector<uint8_t> one = bytes(uint32_t(v) * 1000u, 4);
      pay.insert(pay.end(), one.begin(), one.end());
      count++;
      if (*end == ',') p = end + 1;
      else if (*end == '\0') break;
      else return false;
    }
    if (count == 0) return false;
    out = {0x29, std::move(pay)};
    return true;
  }
  for (const Kind &k : kinds) {
    const std::string n = k.name;
    if (name.rfind(n, 0) != 0 || name.size() == n.size()) continue;
    char *end = nullptr;
    const long v = std::strtol(name.c_str() + n.size(), &end, 10);
    if (*end || v < k.low || v > k.high) continue;
    if (k.code == 0x29 || k.code == 0x21) {  // (kHz; 0x21 has hop flag and slot 0 before it)
      out = {k.code, bytes(uint32_t(v) * 1000, 4)};
      if (k.code == 0x21) out.payload.insert(out.payload.begin(), {uint8_t(n == "hop" ? 1 : 0), 0});
    } else {
      out = {k.code, bytes(uint32_t(v), k.size)};
    }
    return true;
  }
  if (name.rfind("focus", 0) == 0 && name.size() == 6 && (name[5] >= '0' && name[5] <= '2'))
    return out = {0x0E, {0, uint8_t(name[5] - '0')}}, true;
  return false;
}

}  // namespace kp::reply
