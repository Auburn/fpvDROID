// SPDX-License-Identifier: GPL-2.0-or-later
//
// Air unit transmit power levels, model caps, capability fitting, and standby/thermal tracking.
// Aligned with OpenOFDM/tinkerglass-mod-fpvos (include/fpvos_air.h) and kestrel-gnd/kestrel-air.
// Pure logic with no I/O or clock, for host unit tests.
#pragma once
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "../ar8030/osd.h"

namespace fpvos {

inline constexpr int kAirPowerTries = 3;
inline constexpr int64_t kAirPowerEveryMs = 3000;
inline constexpr int kAirHotC = 87;
inline constexpr int kAirWarmC = 88;
inline constexpr int kAirCoolC = 80;
inline constexpr int kAirLeastMw = 25;

enum class AirLevelWho { All, Fine, Pwr400, Gt };

struct AirPowerLevel {
  int mw;
  int dbm;
  AirLevelWho who;
};

inline constexpr AirPowerLevel kAirPowerLevels[] = {
    {25, 13, AirLevelWho::All},     {100, 19, AirLevelWho::All},    {150, 21, AirLevelWho::Fine},
    {200, 22, AirLevelWho::All},    {316, 24, AirLevelWho::Fine},   {400, 25, AirLevelWho::Pwr400},
    {500, 26, AirLevelWho::All},    {1000, 29, AirLevelWho::Gt},    {2000, 32, AirLevelWho::Gt},
    {4000, 35, AirLevelWho::Gt},
};
inline constexpr int kAirPowerCount = int(sizeof kAirPowerLevels / sizeof kAirPowerLevels[0]);

// Index into kAirPowerLevels for a fixed power (mw) or "up to" power (mw + 1); -1 if unknown.
inline int air_power_level(int power) {
  for (int i = 0; i < kAirPowerCount; i++)
    if (power == kAirPowerLevels[i].mw || (i > 0 && power == kAirPowerLevels[i].mw + 1)) return i;
  return -1;
}

// Maximum dBm the air unit model can transmit; 0 if unknown. gt=true for GT Pro (two antennas share power).
inline int air_model_max_dbm(const std::string &model, bool &gt) {
  gt = model.find("GT Pro") != std::string::npos;
  if (gt) return 34;
  if (model.find("P1 Air") != std::string::npos) return 23;
  if (model.find("Draco") != std::string::npos) return 28;
  if (model.find("Ascent Lite+") != std::string::npos) return 26;
  if (model.find("Ascent Lite") != std::string::npos) return 19;
  return 0;
}

// Clamp requested power (preserving fixed vs "up to") to what this air unit supports.
// Sending an unsupported level causes kestrel-air to fall back to "up to 500 mW", so clamp down instead.
inline int air_power_clamp(int power, const std::string &model, bool fine, bool pwr400) {
  const int row = air_power_level(power);
  if (row < 0) return power;
  const bool up_to = row > 0 && power != kAirPowerLevels[row].mw;
  bool gt = false;
  const int can = air_model_max_dbm(model, gt);
  const bool known = can > 0 || model.find("Nexus X5") != std::string::npos;
  const int most = can == 19 ? 100 : (can == 23 || !known) ? 200 : gt ? 4000 : 500;
  int best = kAirPowerLevels[0].mw;
  for (int i = 0; i < kAirPowerCount && kAirPowerLevels[i].mw <= most; i++) {
    const AirLevelWho who = kAirPowerLevels[i].who;
    const int mw = kAirPowerLevels[i].mw;
    if (mw > kAirPowerLevels[row].mw) break;
    if (who == AirLevelWho::Fine && !fine) continue;
    if (up_to && mw == 200 && known && !fine) continue;  // "up to 200" arrived with fine_power
    if (who == AirLevelWho::Pwr400 && (!fine || !pwr400)) continue;
    if (who == AirLevelWho::Gt && !fine) continue;
    best = mw + (i > 0 && up_to ? 1 : 0);
  }
  return best;
}

// List of selectable mW levels for the connected air unit (empty model = common subset up to 200 mW).
inline std::vector<int> air_power_offer(const std::string &model, bool fine, bool pwr400) {
  bool gt = false;
  const int can = air_model_max_dbm(model, gt);
  const bool known = can > 0 || model.find("Nexus X5") != std::string::npos;
  const int most = can == 19 ? 100 : (can == 23 || !known) ? 200 : gt ? 4000 : 500;
  std::vector<int> out;
  for (int i = 0; i < kAirPowerCount && kAirPowerLevels[i].mw <= most; i++) {
    const AirLevelWho who = kAirPowerLevels[i].who;
    const int mw = kAirPowerLevels[i].mw;
    if ((who == AirLevelWho::Fine || (mw == 200 && known)) && !fine) continue;
    if (who == AirLevelWho::Pwr400 && (!fine || !pwr400)) continue;
    if (who == AirLevelWho::Gt && !fine) continue;
    out.push_back(mw);
  }
  return out;
}

// Tracks power and standby-while-disarmed requests against the air unit's Type 4 / Type 5 telemetry.
struct AirPowerControl {
  static constexpr int kAskPower = 1;
  static constexpr int kAskLow = 2;

  int want_power = 0;    // 0: keep as-is
  int want_low = -1;     // -1: keep as-is, 0: off, 1: low power while disarmed
  bool heard = false;
  uint64_t count0 = 0;
  uint32_t models0 = 0, infos0 = 0, versions0 = 0;
  int power_tries = 0, low_tries = 0;
  int64_t power_ms = 0, low_ms = 0;

  // Fit requested power to the current air unit's reported capabilities.
  // Returns 0 if the air unit has not yet reported the capability info needed to validate this level.
  int fit_power(int power, const ar8030::AirReport &r) const {
    const int i = air_power_level(power);
    if (i < 0) return power;
    if (kAirPowerLevels[i].mw <= kAirLeastMw) return power;  // 25 mW is universal
    const AirLevelWho who = kAirPowerLevels[i].who;
    // Wait for Type 4/0x50 only for capability-gated levels (Fine, Pwr400, Gt); standard 100/200 mW still work on older firmware.
    if (who != AirLevelWho::All && r.versions == 0) return 0;
    if (who == AirLevelWho::Pwr400 && r.infos == 0) return 0;
    if (who == AirLevelWho::Gt && r.models == 0) return 0;
    const bool pwr400 = (r.has & ar8030::kAirPwr400) != 0;
    return air_power_clamp(power, r.model, r.fine_power, pwr400);
  }

  // Called periodically while linked (or !linked to reset link baseline).
  // Returns bitmask of kAskPower | kAskLow; sets *send_power to the fitted mW when kAskPower is set.
  int step(int power, int low_power, const ar8030::AirReport &r, bool linked, int64_t now_ms, int &send_power) {
    send_power = 0;
    if (want_power != power) power_tries = 0;
    if (want_low != low_power) low_tries = 0;
    want_power = power;
    want_low = low_power;

    if (!linked) {
      heard = false;
      count0 = r.count;
      models0 = r.models;
      infos0 = r.infos;
      versions0 = r.versions;
      power_tries = low_tries = 0;
      return 0;
    }
    if (r.count == count0 && !heard) return 0;
    heard = true;

    int ask = 0;
    const auto due = [&](int &tries, int64_t &last) {
      if (tries >= kAirPowerTries || (tries > 0 && now_ms - last < kAirPowerEveryMs)) return false;
      tries++;
      last = now_ms;
      return true;
    };

    if (want_power > 0) {
      const int fitted = fit_power(want_power, r);
      if (fitted > 0 && r.power != fitted && due(power_tries, power_ms)) {
        ask |= kAskPower;
        send_power = fitted;
      }
    }
    // Check against Type 4 low_setting only (matches fpvos_air.h): never compare against live Type 5 low_power,
    // which reflects armed/thermal state rather than the configured standby setting.
    if (want_low >= 0 && r.low_setting >= 0 && r.low_setting != want_low && due(low_tries, low_ms)) {
      ask |= kAskLow;
    }
    return ask;
  }
};

}  // namespace fpvos
