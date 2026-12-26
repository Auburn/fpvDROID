// fpvDROID desktop: the spectrum, from the radio's words (native/radio/radio.h, Radio::spectrum_json). See state.h.
#include <algorithm>
#include <cmath>

#include "channels.h"
#include "json.h"
#include "state.h"

namespace kp::desk {

bool Spectrum::empty() const {
  return std::none_of(db.begin(), db.end(), [](float x) { return !std::isnan(x); });
}

bool Spectrum::operator==(const Spectrum &o) const {
  const auto same = [](float a, float b) { return a == b || (std::isnan(a) && std::isnan(b)); };
  return first_mhz == o.first_mhz && bin_mhz == o.bin_mhz && at_mhz == o.at_mhz && at_width_mhz == o.at_width_mhz &&
         sweeps == o.sweeps && carriers == o.carriers && signals == o.signals &&
         std::equal(db.begin(), db.end(), o.db.begin(), o.db.end(), same);
}

std::optional<Spectrum> Spectrum::parse(const std::string &json) {
  const auto o = Json::parse(json);
  if (!o || !(*o)["db"].is(Json::Kind::Array) || !((*o)["bin_mhz"].num() > 0)) return std::nullopt;
  Spectrum s;
  s.first_mhz = (*o)["first_mhz"].num();
  s.bin_mhz = (*o)["bin_mhz"].num();
  s.at_mhz = (*o)["at_mhz"].num();
  s.at_width_mhz = (*o)["at_width_mhz"].num(33);
  s.sweeps = static_cast<int>((*o)["sweeps"].whole());
  const auto &db = (*o)["db"].items();
  s.db.reserve(db.size());
  for (const Json &v : db) s.db.push_back(static_cast<float>(v.num(NAN)));  // null: not seen yet
  for (const Json &c : (*o)["carriers"].items())
    if (const double mhz = c["mhz"].num(); mhz > 0)
      s.carriers.push_back({mhz, c["width"].num(), static_cast<float>(c["snr"].num()), signal_kind(c["kind"].str())});
  for (const Json &a : (*o)["signals"].items()) {
    const auto kind = signal_kind(a["kind"].str());
    if (!kind) continue;  // one this app does not know yet
    const double lo = a["lo_mhz"].num(NAN), hi = a["hi_mhz"].num(NAN);
    if (hi > lo) s.signals.push_back({lo, hi, *kind, a["label"].str(label(*kind)), a["active"].flag(true)});
  }
  return s;
}

}  // namespace kp::desk
