// fpvDROID desktop: the spectrum. See state.h.
#include <algorithm>
#include <cmath>

#include "state.h"

namespace kp::desk {

bool Spectrum::empty() const {
  return std::none_of(db.begin(), db.end(), [](float x) { return !std::isnan(x); });
}

bool Spectrum::operator==(const Spectrum &o) const {
  const auto same = [](float a, float b) { return a == b || (std::isnan(a) && std::isnan(b)); };
  return first_mhz == o.first_mhz && bin_mhz == o.bin_mhz && at_mhz == o.at_mhz && at_width_mhz == o.at_width_mhz &&
         sweeps == o.sweeps && carriers == o.carriers && signals == o.signals && elrs_seen == o.elrs_seen &&
         std::equal(db.begin(), db.end(), o.db.begin(), o.db.end(), same);
}

}  // namespace kp::desk
