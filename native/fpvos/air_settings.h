// SPDX-License-Identifier: GPL-2.0-or-later
//
// Air unit camera, encoder, and rate strategy settings state machine.
// Aligned with OpenOFDM/tinkerglass-mod-fpvos (include/fpvos_air_set.h) and kestrel-gnd.
//
// Each setting defaults to kAirSetUnset ("Keep"): nothing is sent until the user chooses a value.
// Once chosen, it is sent once per air unit and again if the air unit restarts (run= changes),
// gated by the air unit's reported capability bitmask (ar8030::AirReport::has).
// Pure logic with no I/O or clock, for host unit tests.
#pragma once
#include <array>
#include <climits>
#include <cstdint>
#include <cstring>
#include <string>

#include "../ar8030/osd.h"
#include "air_state.h"

namespace fpvos {

inline constexpr int32_t kAirSetUnset = INT32_MIN;  // Keep (do not send)

enum AirSetId {
  kSetRotate = 0,
  kSetScene,
  kSetEv,
  kSetWb,
  kSetSaturation,
  kSetContrast,
  kSetSharpness,
  kSetDnr,
  kSetFocus,
  kSetExposure,
  kSetFlicker,
  kSetKbps,
  kSetStrategy,
  kAirSetCount
};

struct AirSetSpec {
  const char *cmd_prefix;  // prefix in commands.h (e.g. "ev", "awb", "maxrate")
  uint8_t cmd;             // FE A5 command code
  uint8_t len;             // payload bytes
  uint32_t has;            // required ar8030::kCam* / kAir* bit (0: always supported)
};

inline constexpr AirSetSpec kAirSetSpecs[kAirSetCount] = {
    {"angle",    0x06u, 4u, ar8030::kCamRotate},
    {"scene",    0x01u, 4u, ar8030::kCamScene},
    {"ev",       0x02u, 4u, ar8030::kCamEv},
    {"awb",      0x05u, 4u, ar8030::kCamWb},
    {"sat",      0x03u, 4u, ar8030::kCamSat},
    {"contrast", 0x27u, 4u, ar8030::kCamContrast},
    {"sharp",    0x04u, 4u, ar8030::kCamSharpness},
    {"dnr",      0x1Bu, 4u, ar8030::kCam3dnr},
    {"focus",    0x0Eu, 2u, ar8030::kCamFocus},
    {"maxexp",   0x43u, 4u, ar8030::kAirMaxExp},
    {"flicker",  0x45u, 1u, ar8030::kAirFlicker},
    {"maxrate",  0x40u, 4u, 0u},
    {"strategy", 0x25u, 1u, 0u},
};

// Command string for commands.h (e.g. "ev-10", "awb5500", "focus2", "maxrate20000").
inline std::string air_set_command(int id, int32_t value) {
  if (id < 0 || id >= kAirSetCount || value == kAirSetUnset) return {};
  return std::string(kAirSetSpecs[id].cmd_prefix) + std::to_string(value);
}

struct AirSettingsState {
  Id air{};
  uint32_t run = 0;
  std::array<int32_t, kAirSetCount> sent{};
  bool known = false;
  uint32_t infos0 = 0;

  AirSettingsState() { clear_sent(); }

  void clear_sent() { sent.fill(kAirSetUnset); }

  // Called periodically while linked and idle.
  // Returns the next AirSetId to send (marking it as sent), or -1 if nothing is due.
  // After kSetRotate is returned, the caller should re-send the active video mode so the camera restarts rotated.
  int step(const std::array<int32_t, kAirSetCount> &want, const ar8030::AirReport &r, const Id &cur_air,
           bool linked, bool armed) {
    if (!linked) {
      known = false;
      return -1;
    }
    if (!known || (r.run != 0 && r.run != run)) {
      const bool have_info = r.infos > 0;
      if (!known && !have_info) {
        // Older firmware without Type 0x50 info: still allow capability-free settings (maxrate, strategy) once linked.
        if (r.count == 0) return -1;
        for (int i = 0; i < kAirSetCount; i++) {
          if (kAirSetSpecs[i].has != 0u || want[i] == kAirSetUnset || want[i] == sent[i]) continue;
          sent[i] = want[i];
          return i;
        }
        return -1;
      }
      known = true;
      const bool other = cur_air != air;
      if (other || r.run == 0 || r.run != run) {
        // Rotate is persisted by the air unit and costs ~1 s of video when resent; preserve it across same-unit reboots.
        const int32_t turned = other ? kAirSetUnset : sent[kSetRotate];
        clear_sent();
        sent[kSetRotate] = turned;
      }
      air = cur_air;
      run = r.run;
    }
    for (int i = 0; i < kAirSetCount; i++) {
      if (want[i] == kAirSetUnset || want[i] == sent[i]) continue;
      if ((kAirSetSpecs[i].has & ~r.has) != 0u) continue;
      if (i == kSetRotate && armed) continue;
      if (i == kSetWb && want[i] == -1 && (r.has & ar8030::kCamWbLock) == 0u) continue;
      sent[i] = want[i];
      return i;
    }
    return -1;
  }
};

}  // namespace fpvos
