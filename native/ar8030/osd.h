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

struct OsdScreen {
  static constexpr int kCols = 53, kRows = 20;
  uint8_t cell[kRows][kCols] = {};  // character code in the Betaflight font; 0 or space: nothing
  uint64_t count = 0;               // screens received
};

// What the air unit says of itself, once a second (type 5; kestrel-air src/ground/reports.c send_period).
struct AirReport {
  static constexpr int kNoTemp = -1000;
  int temp_c = kNoTemp;  // its processor's
  int power = 0;         // the transmit power it is set to (ar8030::Link::set_air_power)
  // What it is transmitting with, dBm: its radio's power detector (TSSI, in quarters of a dBm: 489 of a P1 Air's log
  // lines at 21 dBm averaged 21.4), smoothed over a few reports as single readings jump. 0: not said.
  float dbm = 0;
  uint64_t count = 0;    // reports received
  int low_power = -1;    // 1: in low power now (disarmed, with its standby on), 0: not, -1: not said
  // kestrel-air's info message (type 0x50): "key=value" lines, as far as printable. modes: the value of modes=, the
  // video modes it runs ("1920x1080@60,1280x720@90"), only digits, x, @ and commas. Empty: not said.
  std::string info, modes;
  // Its settings report (type 3): the camera's settings, at the places the settings command (commands.h) has them.
  int strips = 0, strips_most = 0;  // "strips=N/M": how many a picture comes in now, and at most; 0: not said
  bool have_settings = false;
  uint8_t settings[49] = {};
};

class Osd {
public:
  // Telemetry as it comes: the socket's data, or a block of the Wi-Fi receiver's (zeros behind). True: a new screen.
  bool push(const uint8_t *d, size_t n) {
    bool fresh = false;
    size_t i = 0;
    if (_want) {  // an info message is longer than a packet: its rest comes first in the next
      if (n >= 2 && d[0] == 0xFE && d[1] == 0xA5) {
        _want = 0;  // (the rest never came)
      } else {
        i = n < _want ? n : _want;
        _cut.insert(_cut.end(), d, d + i);
        if (!(_want -= i)) take_info(_cut.data(), _cut.size());
      }
    }
    for (; i + 11 <= n;) {
      if (d[i] != 0xFE || d[i + 1] != 0xA5) {
        i++;
        continue;
      }
      const size_t len = size_t(d[i + 4] | d[i + 5] << 8) >> 4;
      if (d[i + 6] == 5 && len >= 34 && i + 21 <= n) {
        const int t = int8_t(d[i + 7]);  // (0: it has no reading, 127: off its scale)
        _air.temp_c = t == 0 || t == 127 ? AirReport::kNoTemp : t;
        _air.power = d[i + 15] | d[i + 16] << 8;
        if (len >= 31 && i + 37 <= n && d[i + 36])
          _air.dbm = _air.dbm ? _air.dbm + (d[i + 36] / 4.0f - _air.dbm) / 4 : d[i + 36] / 4.0f;
        _air.low_power = len >= 30 && i + 36 <= n ? d[i + 35] & 1 : -1;
        _air.count++;
        i += 7 + len;
      } else if (d[i + 6] == 3 && len >= 50 && i + 6 + len <= n) {
        std::memcpy(_air.settings, d + i + 7, sizeof _air.settings);
        _air.have_settings = true;
        i += 6 + len;
      } else if (d[i + 6] == 0x50 && len <= kLongestInfo) {
        if (i + 7 + len > n) {
          _cut.assign(d + i + 7, d + n), _want = i + 7 + len - n;
          break;
        }
        take_info(d + i + 7, len);
        i += 7 + len;
      } else if (d[i + 6] == 2 && i + 7 + len <= n) {
        for (size_t k = 0; k < len; k++) fresh |= byte(d[i + 7 + k]);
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

  static uint8_t crc8(uint8_t crc, uint8_t v) {  // DVB-S2
    crc ^= v;
    for (int i = 0; i < 8; i++) crc = uint8_t(crc & 0x80 ? (crc << 1) ^ 0xD5 : crc << 1);
    return crc;
  }

  void take_info(const uint8_t *p, size_t size) {
    std::string text;
    for (size_t i = 0; i < size; i++)
      if (p[i] == '\n' || (p[i] >= 0x20 && p[i] < 0x7f)) text += char(p[i]);
    if (text.find('=') == std::string::npos) return;
    _air.info = text, _air.modes.clear();
    _air.strips = _air.strips_most = 0;
    if (const size_t at = text.find("strips="); at != std::string::npos && at + 9 < text.size() && text[at + 8] == '/')
      _air.strips = text[at + 7] - '0', _air.strips_most = text[at + 9] - '0';
    for (size_t at = 0; at < text.size();) {
      size_t end = text.find('\n', at);
      if (end == std::string::npos) end = text.size();
      if (text.compare(at, 6, "modes=") == 0)
        for (size_t i = at + 6; i < end; i++)
          if (std::strchr("0123456789x@,", text[i])) _air.modes += text[i];
      at = end + 1;
    }
  }

  static constexpr size_t kLongestInfo = 2000;
  std::vector<uint8_t> _cut;  // an info message so far
  size_t _want = 0;           // bytes of it still to come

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
    for (size_t i = 3; i + 4 <= size;) {
      const size_t total = p[i], row = p[i + 1], col = p[i + 2];
      if (total < 4 || i + total > size) break;  // (a long screen can arrive cut: what came before is good)
      for (size_t k = 0; k + 4 < total && row < size_t(OsdScreen::kRows) && col + k < size_t(OsdScreen::kCols); k++)
        _screen.cell[row][col + k] = p[i + 4 + k];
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
