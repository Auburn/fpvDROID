#include "fold_check.h"

#include <algorithm>

namespace kp {

void FoldCheck::step(double centre_hz, const std::vector<Hump> &whole, const std::vector<CutSignal> &cut,
                     double edge_hz) {
  Step s{centre_hz, edge_hz, {}};
  for (const Hump &h : whole)
    s.seen.push_back({centre_hz + h.offset_hz - h.width_hz / 2, centre_hz + h.offset_hz + h.width_hz / 2, h.snr_db});
  // (a cut signal's level is its part's median, not its peak: some dB less for the same signal)
  for (const CutSignal &c : cut) s.seen.push_back({centre_hz + c.f0_hz, centre_hz + c.f1_hz, c.snr_db + kCutDb});
  _steps.push_back(std::move(s));
}

bool FoldCheck::ghost(double p_hz, float p_db, double of_hz, float of_db, double fs) const {
  if (of_db < p_db + kWeakerDb || std::fabs(std::fabs(p_hz - of_hz) - fs) > kNearHz) return false;
  // how far the transmitter was from the centre of the step that saw the ghost best
  double near = 0;
  float best = -1e9f;
  const auto at_place = [&](const Step &s) {
    float db = -1e9f;
    for (const Seen &x : s.seen)
      if (x.f0 - kNearHz <= p_hz && p_hz <= x.f1 + kNearHz) db = std::max(db, x.snr_db);
    return db;
  };
  for (const Step &s : _steps)
    if (const float db = at_place(s); db > best) best = db, near = std::fabs(of_hz - s.centre);
  return std::any_of(_steps.begin(), _steps.end(), [&](const Step &s) {
    return std::fabs(p_hz - s.centre) <= s.edge - kInViewHz && std::fabs(of_hz - s.centre) > near + kFurtherHz &&
           at_place(s) < p_db - kWeakerDb;
  });
}

}  // namespace kp
