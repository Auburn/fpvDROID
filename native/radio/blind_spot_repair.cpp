#include "blind_spot_repair.h"

#include <cmath>

#include "log.h"
#include "unfold.h"

namespace kp {

BlindSpotRepair::At BlindSpotRepair::next(const Stream &s, int64_t t_ms) {
  if (s.at_ceiling) _ceiling_ms = t_ms;
  const bool wanted = _wanted.load(std::memory_order_relaxed) && _allowed.load(std::memory_order_relaxed) &&
                      _repairable.load(std::memory_order_relaxed) &&
                      std::fabs(s.shift_hz) < DcRestore::kNearHz && s.fs != Unfolder::kFs;
  const At at = !wanted ? At::None : s.combined && t_ms - _ceiling_ms >= kCeilingMs ? At::Sum : At::Paths;
  if (at != _at) {
    _at = at;
    for (auto &d : _path) d.reset(s.fs);
    _path[0].mend(at == At::Paths);
    _seen = _clipped = 0;  // (the stages count from their reset)
    KP_LOGI("radio: adapter's DC filter %s", at == At::None  ? "left as it is"
                                             : at == At::Sum ? "undone, on the antennas' sum"
                                                             : "undone");
  } else if (at != At::None && t_ms - _look_ms >= kLookMs) {
    _look_ms = t_ms;
    log_news(_path[0].stats());
  }
  return at;
}

void BlindSpotRepair::at_gain(double db) {
  if (db == _gain_db) return;
  _gain_db = db;
  for (auto &d : _path) d.at_gain(db);
  _tau_us = _path[0].tau() * 1e6;  // (measured at that gain before: not a new measurement to log)
}

void BlindSpotRepair::run(std::vector<cf> &a, std::vector<cf> *b, BankHoles holes) {
  holes.runs(a.size(), [&](size_t from, size_t to, bool hole) {
    if (hole) return;
    _path[0].run(a.data() + from, to - from);
    if (b) _path[1].run(b->data() + from, to - from);
  });
}

// What has changed about path A's stage since the last look.
void BlindSpotRepair::log_news(const DcRestore::Stats &s) {
  if (std::fabs(s.tau_us - _tau_us) > 0.05 * _tau_us) {
    KP_LOGI("radio: adapter's DC filter measured at %.1f us (was taken as %.1f)", s.tau_us, _tau_us);
    _tau_us = s.tau_us;
  }
  if (s.stepping != _stepping) {
    _stepping = s.stepping;
    KP_LOGI("radio: adapter's gain %s",
            s.stepping ? "is stepping (its own control): its DC filter is left as it is meanwhile"
                       : "keeps still again: its DC filter is undone");
  }
  const uint64_t seen = s.seen - _seen, clipped = s.clipped - _clipped;
  _seen = s.seen;
  _clipped = s.clipped;
  const bool overload = _overload ? clipped * 10 > seen : clipped * 2 > seen;
  if (overload != _overload) {
    _overload = overload;
    KP_LOGI("radio: signal %s for the adapter%s", overload ? "too strong" : "no longer too strong",
            overload ? " (its samples are clipped; made up where they are)" : "");
  }
}

}  // namespace kp
