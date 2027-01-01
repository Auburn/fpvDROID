// SPDX-License-Identifier: GPL-2.0-or-later
//
// The flight controller's OSD as an fpvOS air unit sends it, in its telemetry. Telemetry packets are
//   FE A5, 2 bytes of counters, length * 16 (2 bytes, low first), type, the data, 4 bytes of check
// and type 2 carries the flight controller's MSP. The air unit does not pass Betaflight's DisplayPort on as it is: a
// whole screen refresh is one MSP v2 message of function 182,
//   35, a number (2 bytes), then for each string: its record's length (these 4 included), row, column, attribute,
//   the characters
// on Betaflight's canvas of 53 x 20 cells. (The format as fpvOS's ground station reads it: kestrel-gnd msp/msp_osd.cpp.)
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace ar8030 {

// Camera and air unit capability flags (from type 0x50 info message: cam_ctrl= and key=1 lines, matching
// OpenOFDM/tinkerglass-mod-fpvos ar8030_osd.h).
inline constexpr uint32_t kCamRotate    = 0x001u;
inline constexpr uint32_t kCamScene     = 0x002u;
inline constexpr uint32_t kCamEv        = 0x004u;
inline constexpr uint32_t kCamWb        = 0x008u;  // auto and kelvin
inline constexpr uint32_t kCamWbLock    = 0x010u;
inline constexpr uint32_t kCamSat       = 0x020u;
inline constexpr uint32_t kCamContrast  = 0x040u;
inline constexpr uint32_t kCamSharpness = 0x080u;
inline constexpr uint32_t kCam3dnr      = 0x100u;
inline constexpr uint32_t kCamFocus     = 0x200u;
inline constexpr uint32_t kAirMaxExp    = 0x400u;
inline constexpr uint32_t kAirFlicker   = 0x800u;
inline constexpr uint32_t kAirPwr400    = 0x1000u;
// An air unit that lists no cam_ctrl= (and is not a P1 Air) has all camera controls except WB lock.
inline constexpr uint32_t kCamUnlisted  = 0x3efu;

// Legacy video mode feature flags from type 0x50 key=1 lines (used when modes= is not listed).
inline constexpr uint32_t kVid50fps     = 0x01u;
inline constexpr uint32_t kVid720p90    = 0x02u;
inline constexpr uint32_t kVid864p120   = 0x04u;
inline constexpr uint32_t kVid864p144   = 0x08u;
inline constexpr uint32_t kVid1080p120  = 0x10u;

// Castagnoli CRC-32C (poly 0x82F63B78, init 0, no final XOR — matches air_message and KA_MSG_INFO).
inline uint32_t crc32c_raw(const uint8_t *data, size_t len) {
  uint32_t c = 0u;
  for (size_t i = 0u; i < len; i++) {
    c ^= data[i];
    for (int b = 0; b < 8; b++) c = (c & 1u) ? ((c >> 1) ^ 0x82f63b78u) : (c >> 1);
  }
  return c;
}

struct OsdScreen {
  static constexpr int kCols = 53, kRows = 20;
  uint8_t cell[kRows][kCols] = {};  // character code in the Betaflight font; 0 or space: nothing
  uint8_t attr[kRows][kCols] = {};  // DisplayPort attribute; low 2 bits are font page
  uint64_t count = 0;               // screens received
};

// What the air unit says of itself (type 5 periodic report, type 4 version/standby, type 0x50 info, type 3 settings).
struct AirReport {
  static constexpr int kNoTemp = -1000;
  int temp_c = kNoTemp;  // its processor's
  int power = 0;         // the transmit power it is set to (ar8030::Link::set_air_power)
  // What it is transmitting with, dBm: its radio's power detector (TSSI, in quarters of a dBm), smoothed over a few
  // reports as single readings jump. 0: not said.
  float dbm = 0;
  uint8_t dbm4 = 0;      // last raw TSSI reading in 1/4 dBm
  uint64_t count = 0;    // type 5 reports received
  int low_power = -1;    // 1: in low power now (disarmed/hot), 0: not, -1: not said
  int low_setting = -1;  // 1: configured for low power while disarmed, 0: not, -1: unknown (type 4, every 2 s)
  int encoder = -1;      // 1: video encoder running, 0: not, -1: unknown
  int paused = -1;       // 1: video held back until start command, 0: not, -1: unknown
  uint8_t no_picture = 0;
  uint8_t not_sent = 0;  // 0..15
  // kestrel-air's info message (type 0x50): "key=value" lines, verified by CRC-32C.
  std::string info, modes, modes4x3, model;
  uint32_t models = 0, infos = 0, versions = 0;
  uint32_t has = 0;      // kCam* | kAir*
  uint32_t run = 0;      // hex boot run ID, 0: not said
  bool fine_power = false;     // type 4: supports 150, 200 (up to), 316 mW levels
  bool p864 = false;           // type 4: supports 864p120
  uint32_t video_keys = 0;     // kVid* from type 0x50 key=1 lines
  bool videos_listed = false;  // true if modes= was present in info
  float camlock = 0;           // max fps for camera sync, 0: unsupported
  // Its settings report (type 3): the camera's settings, at the places the settings command (commands.h) has them.
  int strips = 0, strips_most = 0;  // "strips=N/M": how many a picture comes in now, and at most; 0: not said
  bool have_settings = false;
  uint8_t settings[49] = {};
};

// Ascent Lite+ has a front end behind the radio detector: map raw TSSI reading to true output dBm.
inline float lite_plus_dbm(float read, unsigned set_mw) {
  static constexpr struct {
    uint16_t mw;
    uint8_t dbm;
  } lv[] = {{25, 13}, {100, 19}, {150, 21}, {200, 22}, {316, 24}, {400, 25}, {500, 26}};
  if (read <= 0.0f) return 0.0f;
  float most = 26.0f;
  const float dbm = 13.0f + (4.0f * read - 77.0f) * (13.0f / 68.0f);
  for (const auto &l : lv)
    if (set_mw == l.mw || set_mw == l.mw + 1u) most = float(l.dbm);
  return dbm > most ? most : dbm < 1.0f ? 1.0f : dbm;
}

// Calibrated transmit power in dBm for the reported air unit model.
inline float calibrated_dbm(const AirReport &r) {
  if (r.dbm <= 0.0f) return 0.0f;
  if (r.model.find("Ascent Lite+") != std::string::npos) return lite_plus_dbm(r.dbm, unsigned(r.power));
  if (r.model.find("GT Pro") != std::string::npos) return r.dbm + 2.0f;
  return r.dbm;
}

class Osd {
public:
  // Telemetry as it comes: the socket's data, or a block of the Wi-Fi receiver's (zeros behind). True: a new screen.
  bool push(const uint8_t *d, size_t n) {
    if (!d) return false;
    bool fresh = false;
    info_push(d, n);
    for (size_t i = 0; i + 11 <= n;) {
      if (d[i] != 0xFE || d[i + 1] != 0xA5) {
        i++;
        continue;
      }
      const size_t len = size_t(d[i + 4] | d[i + 5] << 8) >> 4;
      const uint8_t type = d[i + 6];
      if (type == 5 && len >= 34 && i + 21 <= n) {
        const int t = int8_t(d[i + 7]);  // (0: it has no reading, 127: off its scale)
        _air.temp_c = t == 0 || t == 127 ? AirReport::kNoTemp : t;
        _air.power = d[i + 15] | d[i + 16] << 8;
        if (len >= 31 && i + 37 <= n && d[i + 36]) {
          const float cur = d[i + 36] / 4.0f;
          _air.dbm4 = d[i + 36];
          _air.dbm = _air.dbm ? _air.dbm + (cur - _air.dbm) / 4.0f : cur;
        }
        const bool has_state = len >= 30 && i + 36 <= n;
        _air.low_power = has_state ? (d[i + 35] & 1) : -1;
        _air.encoder = has_state ? ((d[i + 35] >> 1) & 1) : -1;
        _air.paused = has_state ? ((d[i + 35] >> 2) & 1) : -1;
        if (len >= 39 && i + 45 <= n) {
          _air.no_picture = d[i + 43];
          _air.not_sent = d[i + 44] & 15u;
        }
        _air.count++;
        i += 7 + len;
      } else if (type == 4 && len >= 16 && i + 22 <= n) {
        _air.low_setting = d[i + 21] & 1;
        const bool ka = d[i + 7] == 'K' && d[i + 8] == 'A';
        _air.fine_power = ka && (d[i + 10] & 0x80u) != 0;
        _air.p864 = ka && (d[i + 10] & 0x40u) != 0;
        _air.versions++;
        i += 7 + len;
      } else if (type == 3 && len >= 50 && i + 6 + len <= n) {
        std::memcpy(_air.settings, d + i + 7, sizeof _air.settings);
        _air.have_settings = true;
        i += 6 + len;
      } else if (type == 2 && len && i + 7 + len <= n) {
        // len counts the type byte: taking one more puts a 0 into every screen longer than one message.
        for (size_t k = 0; k + 1 < len; k++) fresh |= byte(d[i + 7 + k]);
        i += 7 + len;
      } else {
        i += 2;
      }
    }
    return fresh;
  }
  const OsdScreen &screen() const { return _screen; }
  const AirReport &air() const { return _air; }

private:
  static constexpr size_t kLongest = 8192;  // a bigger size is a damaged header
  static constexpr size_t kInfoMax = 1152;  // kestrel-air sends 1024 at most, + 11 framing bytes

  static uint8_t crc8(uint8_t crc, uint8_t v) {  // DVB-S2
    crc ^= v;
    for (int i = 0; i < 8; i++) crc = uint8_t(crc & 0x80 ? (crc << 1) ^ 0xD5 : crc << 1);
    return crc;
  }

  static const char *value_of(const char *l, const char *e, const char *key) {
    const size_t n = std::strlen(key);
    return size_t(e - l) > n && !std::memcmp(l, key, n) && l[n] == '=' ? l + n + 1 : nullptr;
  }

  static uint32_t camera_has(const char *v, const char *e) {
    static constexpr struct {
      const char *name;
      uint32_t bit;
    } kNames[] = {{"rotate", kCamRotate},     {"scene", kCamScene},     {"ev", kCamEv},
                  {"wb", kCamWb},             {"wb_lock", kCamWbLock},  {"sat", kCamSat},
                  {"contrast", kCamContrast}, {"sharpness", kCamSharpness}, {"3dnr", kCam3dnr},
                  {"focus", kCamFocus}};
    uint32_t has = 0u;
    while (v < e) {
      const char *to = static_cast<const char *>(std::memchr(v, ',', size_t(e - v)));
      if (!to) to = e;
      for (const auto &k : kNames)
        if (std::strlen(k.name) == size_t(to - v) && !std::memcmp(v, k.name, size_t(to - v))) has |= k.bit;
      v = to + 1;
    }
    return has;
  }

  void info_read(size_t body) {
    static constexpr struct {
      const char *key;
      uint32_t bit;
    } kFlags[] = {{"maxexp", kAirMaxExp}, {"antiflicker", kAirFlicker}, {"pwr400", kAirPwr400}};
    static constexpr struct {
      const char *key;
      uint32_t bit;
    } kVideos[] = {{"50fps", kVid50fps}, {"720p90", kVid720p90}, {"864p144", kVid864p144}, {"1080p120", kVid1080p120}};

    const uint8_t *f = _info, *end = f + 6u + body;
    const uint32_t crc = uint32_t(end[1]) | uint32_t(end[2]) << 8 | uint32_t(end[3]) << 16 | uint32_t(end[4]) << 24;
    if (crc32c_raw(f, 7u + body) != crc) return;

    std::string text;
    for (const uint8_t *p = f + 7; p < end; p++)
      if (*p == '\n' || (*p >= 0x20 && *p < 0x7f)) text += char(*p);
    if (text.find('=') == std::string::npos) return;

    bool listed = false, named = false;
    _air.info = text;
    _air.modes.clear();
    _air.modes4x3.clear();
    _air.has = 0u;
    _air.run = 0u;
    _air.strips = _air.strips_most = 0;
    _air.camlock = 0.0f;
    _air.video_keys = 0u;
    _air.videos_listed = false;

    for (const char *l = reinterpret_cast<const char *>(f + 7), *stop = reinterpret_cast<const char *>(end); l < stop;) {
      const char *e = static_cast<const char *>(std::memchr(l, '\n', size_t(stop - l)));
      if (!e) e = stop;
      const char *v = nullptr;
      if ((v = value_of(l, e, "model"))) {
        _air.model.clear();
        for (const char *p = v; p < e && _air.model.size() < 31; p++) _air.model += (*p >= 0x20 && *p < 0x7f) ? *p : '?';
        named = true;
      } else if ((v = value_of(l, e, "cam_ctrl"))) {
        _air.has |= camera_has(v, e);
        listed = true;
      } else if ((v = value_of(l, e, "run"))) {
        for (const char *p = v; p < e; p++) {
          const uint32_t d = *p >= '0' && *p <= '9' ? uint32_t(*p - '0')
                           : *p >= 'a' && *p <= 'f' ? uint32_t(*p - 'a' + 10)
                           : *p >= 'A' && *p <= 'F' ? uint32_t(*p - 'A' + 10)
                                                    : 0u;
          _air.run = (_air.run << 4) | d;
        }
      } else if ((v = value_of(l, e, "strips"))) {
        if (e - v == 3 && v[0] >= '1' && v[0] <= '9' && v[1] == '/' && v[2] >= '1' && v[2] <= '9') {
          _air.strips = v[0] - '0';
          _air.strips_most = v[2] - '0';
        }
      } else if ((v = value_of(l, e, "camlock"))) {
        float part = 1.0f;
        bool point = false;
        for (const char *p = v; p < e && (*p == '.' || (*p >= '0' && *p <= '9')); p++) {
          if (*p == '.') point = true;
          else if (point) _air.camlock += (part *= 0.1f) * float(*p - '0');
          else if (_air.camlock < 1000.0f) _air.camlock = _air.camlock * 10.0f + float(*p - '0');
        }
      } else if ((v = value_of(l, e, "modes"))) {
        bool in_label = false;
        for (const char *p = v; p < e; p++) {
          if (*p == ',') in_label = false, _air.modes += ',';
          else if (*p == ':') in_label = true;
          else if (!in_label && std::strchr("0123456789x@", *p)) _air.modes += *p;
        }
        _air.videos_listed = true;
      } else if ((v = value_of(l, e, "4x3"))) {
        bool in_label = false;
        for (const char *p = v; p < e; p++) {
          if (*p == ',') in_label = false, _air.modes4x3 += ',';
          else if (*p == ':') in_label = true;
          else if (!in_label && std::strchr("0123456789x@", *p)) _air.modes4x3 += *p;
        }
      } else {
        for (const auto &fl : kFlags)
          if ((v = value_of(l, e, fl.key)) && *v == '1') _air.has |= fl.bit;
        for (const auto &vk : kVideos)
          if ((v = value_of(l, e, vk.key)) && *v == '1') _air.video_keys |= vk.bit;
      }
      l = e + 1;
    }
    _air.models += uint32_t(named);
    if (!listed && _air.model.find("P1 Air") == std::string::npos) _air.has |= kCamUnlisted;
    _air.infos++;
  }

  // Reassemble multi-packet type 0x50 info messages independently so a dropped piece never corrupts other telemetry.
  void info_push(const uint8_t *d, size_t n) {
    if (n >= 6u && d[0] == 0xFE && d[1] == 0xA5 && d[2] == uint8_t(d[3] + d[4] + d[5])) _info_len = 0u;
    for (size_t i = 0u; i < n;) {
      if (!_info_len) {
        while (i + 7u <= n && !(d[i] == 0xFE && d[i + 1u] == 0xA5 && d[i + 6u] == 0x50 &&
                                d[i + 2u] == uint8_t(d[i + 3u] + d[i + 4u] + d[i + 5u])))
          i++;
        if (i + 7u > n) return;
      }
      const uint8_t *h = _info_len ? _info : d + i;
      const size_t body = size_t(uint32_t(h[4]) | uint32_t(h[5]) << 8) >> 4;
      const size_t all = body + 11u;
      if (all > sizeof _info) {
        i += 7u;
        continue;
      }
      const size_t left = all - _info_len;
      const size_t take = left < n - i ? left : n - i;
      std::memcpy(_info + _info_len, d + i, take);
      _info_len += take;
      i += take;
      if (_info_len < all) return;
      _info_len = 0u;
      info_read(body);
    }
  }

  uint8_t _info[kInfoMax] = {};
  size_t _info_len = 0;

  // One byte of the MSP stream: "$X>", flag, function (2), size (2), the payload, check. Messages run over packets.
  bool byte(uint8_t v) {
    _msg.push_back(v);
    const size_t n = _msg.size();
    if ((n == 1 && v != '$') || (n == 2 && v != 'X') || (n == 3 && v != '>' && v != '<')) return restart(v);
    if (n < 8) return false;
    const size_t size = size_t(_msg[6] | _msg[7] << 8);
    if (size > kLongest) return restart(v);
    if (n < 9 + size) return false;
    uint8_t crc = 0;
    for (size_t i = 3; i + 1 < n; i++) crc = crc8(crc, _msg[i]);
    const bool good = crc == _msg.back() && (_msg[4] | _msg[5] << 8) == 182 && take(_msg.data() + 8, size);
    _msg.clear();
    return good;
  }
  bool restart(uint8_t v) {
    _msg.clear();
    if (v == '$') _msg.push_back(v);
    return false;
  }

  bool take(const uint8_t *p, size_t size) {
    if (size < 3 || p[0] != 0x35) return false;
    std::memset(_screen.cell, 0, sizeof _screen.cell);  // each message is the whole screen
    std::memset(_screen.attr, 0, sizeof _screen.attr);
    for (size_t i = 3; i + 4 <= size;) {
      const size_t total = p[i], row = p[i + 1], col = p[i + 2];
      if (total < 4 || i + total > size) break;  // (a long screen can arrive cut: what came before is good)
      for (size_t k = 0; k + 4 < total && row < size_t(OsdScreen::kRows) && col + k < size_t(OsdScreen::kCols); k++) {
        _screen.cell[row][col + k] = p[i + 4 + k];
        _screen.attr[row][col + k] = p[i + 3];
      }
      i += total;
    }
    _screen.count++;
    return true;
  }

  std::vector<uint8_t> _msg;
  AirReport _air;
  OsdScreen _screen;
};

}  // namespace ar8030
