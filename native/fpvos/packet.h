// SPDX-License-Identifier: MIT
//
// The packets a ground's radio sends an fpvOS air unit, written from the source of the radio firmware both ends run:
// Open8030 (MIT, https://github.com/gehee/Open8030: src/mac.c, src/dev_tx.c, src/ap.c, docs/wireless-protocol.md).
//
//   lead (5)     0, length of what follows, 0, 0, sequence's low 4 bits << 4
//   header (8)   58 00, CRC-16 (low byte first), sequence, 0, length of the report (16), number of payloads (0 or 1)
//   descriptor   (4, with a payload) port in bits 0..7, flags 8..11, length 12..31, low byte first; in the header's CRC
//   report (16)  10 00, CRC-16, state | slot << 2 | pairing << 6, channel, value, 0, the ground's identity (4), 0 (4)
//   payload      port 0: the radio's own commands; port 3: the camera app's messages
#pragma once
#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

namespace kp::packet {

using Identity = std::array<uint8_t, 4>;
using Bytes = std::vector<uint8_t>;
constexpr int kRadioPort = 0, kAppPort = 3;
constexpr size_t kLead = 5, kHeader = 8, kReport = 16;

// CRC-16/CCITT from 0, bytes 2 and 3 (its own place) taken as 0.
inline uint16_t check_of(const uint8_t *p, size_t n) {
  uint16_t c = 0;
  for (size_t i = 0; i < n; i++) {
    c ^= uint16_t((i == 2 || i == 3 ? 0 : p[i]) << 8);
    for (int k = 0; k < 8; k++) c = uint16_t((c & 0x8000) ? (c << 1) ^ 0x1021 : c << 1);
  }
  return c;
}

struct Report {
  int state = 2;        // 1: found the air unit, not logged in yet; 2: linked
  bool pairing = false;
  int channel = 15;     // the radio's number of the channel (reply_make.h: channel_index)
  int value = 0x0E;     // the power index, as the goggles say it
  Identity ground{};
};

inline std::array<uint8_t, kReport> report_of(const Report &r) {
  std::array<uint8_t, kReport> b{};
  const int slot = r.state == 2 ? 0 : 8;  // (8: none given yet)
  b[0] = kReport;
  b[4] = uint8_t(r.state | slot << 2 | (r.pairing ? 0x40 : 0));
  b[5] = uint8_t(r.channel), b[6] = uint8_t(slot == 8 ? 0 : r.value);
  std::memcpy(&b[8], r.ground.data(), 4);
  const uint16_t c = check_of(b.data(), b.size());
  b[2] = uint8_t(c), b[3] = uint8_t(c >> 8);
  return b;
}

// The whole packet, lead included. Without a payload: a report alone.
inline Bytes packet_of(int sequence, const Report &r, const Bytes &payload = {}, int port = kAppPort) {
  const size_t head = kHeader + (payload.empty() ? 0 : 4);
  const auto report = report_of(r);
  Bytes b(kLead + head, 0);
  uint8_t *const h = b.data() + kLead;
  h[0] = 0x58, h[4] = uint8_t(sequence), h[6] = kReport, h[7] = payload.empty() ? 0 : 1;
  if (!payload.empty()) {
    const uint32_t d = uint32_t(payload.size()) << 12 | uint32_t(port);
    for (int i = 0; i < 4; i++) h[8 + i] = uint8_t(d >> 8 * i);
  }
  const uint16_t c = check_of(h, head);
  h[2] = uint8_t(c), h[3] = uint8_t(c >> 8);
  b[1] = uint8_t(head + kReport + payload.size()), b[4] = uint8_t(sequence << 4);
  b.insert(b.end(), report.begin(), report.end());
  b.insert(b.end(), payload.begin(), payload.end());
  return b;
}

// What an air unit's radio makes of a packet (ar_mac_decode, ar_ap_report). False: it throws it away.
struct Read {
  int sequence = 0, port = -1;
  Report report;
  Bytes payload;
};
inline bool read(const uint8_t *b, size_t n, Read &out) {
  out = Read();
  if (n < kLead + kHeader + kReport) return false;
  const uint8_t *const h = b + kLead;
  const size_t left = n - kLead, head = kHeader + 4u * h[7];
  if (h[0] != 0x58 || h[1] || h[6] != kReport || h[7] > 1 || head + kReport > left) return false;
  if (check_of(h, head) != (h[2] | h[3] << 8)) return false;
  size_t size = 0;
  if (h[7]) {
    size = (h[8] | h[9] << 8 | h[10] << 16 | size_t(h[11]) << 24) >> 12;
    out.port = h[8];
    if (size > left - head - kReport) return false;
  }
  if (b[0] || b[1] != head + kReport + size || b[2] || b[3] || b[4] & 15) return false;
  const uint8_t *const r = h + head;
  if (r[0] != kReport || check_of(r, kReport) != (r[2] | r[3] << 8)) return false;
  out.sequence = h[4];
  out.report.state = r[4] & 3, out.report.pairing = r[4] >> 6 & 1, out.report.channel = r[5], out.report.value = r[6];
  std::memcpy(out.report.ground.data(), r + 8, 4);
  if ((r[4] >> 2 & 15) != (out.report.state == 2 ? 0 : 8)) return false;
  out.payload.assign(r + kReport, r + kReport + size);
  return true;
}

// ---- the radio's own commands (port 0): 4a, command, length, check (all bytes XOR to 0), payload ----
inline Bytes radio_command(int command, const Bytes &payload) {
  Bytes b = {0x4A, uint8_t(command), uint8_t(payload.size()), 0};
  b.insert(b.end(), payload.begin(), payload.end());
  uint8_t x = 0;
  for (uint8_t v : b) x ^= v;
  b[3] = x;
  return b;
}
// The link's width: 5, 10, 20 or 40 MHz (empty: another).
inline Bytes radio_width(int mhz) {
  const int code = mhz == 5 ? 2 : mhz == 10 ? 3 : mhz == 20 ? 4 : mhz == 40 ? 5 : -1;
  return code < 0 ? Bytes{} : radio_command(9, {uint8_t(code)});
}
// The login's acknowledgement, for synchronization bytes that are all 0 (what an air unit sends).
inline Bytes login_ack() { return radio_command(4, {0x00}); }

}  // namespace kp::packet
