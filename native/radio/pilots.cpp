#include "pilots.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace kp {

void Pilots::next_pass() {
  for (Pilot &p : _list) p.unseen++;
  std::erase_if(_list, [](const Pilot &p) { return p.unseen > kMissedPasses; });
}

std::shared_ptr<const Still> Pilots::still(uint64_t id) const {
  const auto it = std::find_if(_list.begin(), _list.end(), [&](const Pilot &p) { return p.still && p.still_id == id; });
  return it == _list.end() ? nullptr : it->still;
}

std::vector<PilotCopy> Pilots::add(const std::vector<Pilot> &found, double keep_mhz) {
  merge(found);
  return drop_copies(keep_mhz);
}

void Pilots::merge(const std::vector<Pilot> &found) {
  for (Pilot f : found) {
    if (f.still) f.still_id = ++_stills;
    const auto it = std::find_if(_list.begin(), _list.end(),
                                 [&](const Pilot &p) { return p.kind == f.kind && std::fabs(p.mhz - f.mhz) < kSameMhz; });
    if (it == _list.end()) {
      _list.push_back(std::move(f));
      continue;
    }
    // either view may be the one with a picture: the newest there is
    if (!f.still) f.still = it->still, f.still_id = it->still_id;
    if (it->unseen == 0 && f.snr_db < it->snr_db - kWeakerDb) {  // still there, measured better before
      it->seen_ms = f.seen_ms;
      it->still = std::move(f.still), it->still_id = f.still_id;
    } else {
      *it = std::move(f);
    }
  }
  std::stable_sort(_list.begin(), _list.end(), [](const Pilot &a, const Pilot &b) { return a.snr_db > b.snr_db; });
}

std::vector<PilotCopy> Pilots::drop_copies(double keep_mhz) {
  std::vector<Pilot> out, keepers;  // keepers: those kept that are not copies, which the weaker are weighed against
  std::vector<PilotCopy> copies;
  for (const auto &p : _list) {
    if (p.kind != Kind::Analog) {  // only an analog VTX shows a copy of itself, and only another analog one is one
      out.push_back(p);
      continue;
    }
    const auto of = std::find_if(keepers.begin(), keepers.end(), [&](const Pilot &k) {
      return std::fabs(k.mhz - p.mhz) < kCopyMhz && k.snr_db >= p.snr_db + kCopyDb;
    });
    const bool chosen = keep_mhz > 0 && std::fabs(p.mhz - keep_mhz) < kSameMhz;
    if (of == keepers.end()) {
      out.push_back(p);
      keepers.push_back(p);
    } else if (chosen) {
      out.push_back(p);  // listed, but hides nothing
    } else {
      copies.push_back({p.mhz, of->mhz});
    }
  }
  _list.swap(out);
  return copies;
}

WatchPick Pilots::watch_after_scan(double resume_mhz, Kind resume_kind) const {
  WatchPick same, other;
  if (resume_mhz > 0)
    for (const auto &p : _list)
      if (std::fabs(p.mhz - resume_mhz) < kSameMhz) (p.kind == resume_kind ? same : other) = {p.mhz, p.kind};
  if (same.mhz > 0) return same;
  if (other.mhz > 0) return other;
  if (!_list.empty()) return {_list.front().mhz, _list.front().kind};
  return {resume_mhz, resume_kind};
}

}  // namespace kp
