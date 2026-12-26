// fpvDROID desktop, Linux: see pacer_gles.h.
#include "pacer_gles.h"

#include <algorithm>
#include <cmath>

namespace kp::desk {

namespace {
constexpr double kLateStep = 0.5e-3;  // a miss brings the next presents forward by this ...
constexpr double kLeast = 0.2e-3;     // ... and none is begun later than this before its refresh
}  // namespace

double FramePacer::refresh_after(double t) const { return _at + std::ceil((t - _at) / _period - 1e-6) * _period; }
double FramePacer::grace() const { return std::min(1.5e-3, _period / 4); }

double FramePacer::due(double now) {
  if (!known(now)) return 0;
  // its time has come, and it has not been used yet: still now, however often this is asked
  if (_aim > 0 && now >= _aim && now - _aim < _period / 2) return _aim;
  _aim_refresh = refresh_after(std::max(now + _lead, _taken + _period / 2));  // one present a refresh
  return _aim = _aim_refresh - _lead;
}

double FramePacer::presented(uint64_t id, double began) {
  _latest = id;
  if (!known(began)) {
    _aim = _taken = 0;
    return 0;
  }
  const double late_by = _aim > 0 && began >= _aim - 1e-4 ? began - _aim : _period;
  // only a present that went up when due() said tells how late is too late: others were never meant to be just in time
  const bool aimed = late_by <= grace();
  const double goes = aimed ? _aim_refresh : refresh_after(began + _lead);
  // One that is late itself (the thread did not get to run) has the next no later: if it misses its refresh, the next
  // takes its place in the one after, and none goes by with nothing new.
  _taken = late_by < _period / 2 ? _aim_refresh : goes;
  if (aimed) {
    _wait.push_back({id, goes, _lead});
    if (_wait.size() > 32) _wait.pop_front();
  } else {  // one that is up for the same refresh and takes the place of an aimed one says nothing of that one's time
    while (!_wait.empty() && _wait.back().refresh > goes - _period / 2) _wait.pop_back();
  }
  _aim = 0;
  return goes;
}

void FramePacer::in_time() {
  _in_a_row = 0;
  if (++_on_time >= 2 * kMisses) _settled = false;  // (it may have become quicker: that is looked for in larger steps)
  _lead = std::max(kLeast, _lead - (_settled ? kLateStep / kMisses : _period / 200));
}

void FramePacer::late(uint64_t id) {
  if (id <= _answered) return;  // begun before the last one that was late was known to be, and put right with it
  _answered = _latest;
  _on_time = 0;
  // Several in a row: the compositor's own time has changed (or this is the start), and larger steps get there.
  if (++_in_a_row >= 3) _settled = false;
  else if (_in_a_row == 1) _settled = true;
  const double step = std::min(kLateStep * (1 << std::min(_in_a_row - 1, 5)), _period / 4);
  _lead = std::min(_lead + step, 2 * _period);
}

void FramePacer::shown(uint64_t id, double at, double period) {
  if (!(period > 0)) return forget();
  if (_period <= 0 || std::abs(period - _period) > 0.02 * _period) {  // the first, or another screen's
    forget();
    _lead = period / 2;
  }
  _at = at;
  _period = period;
  while (!_wait.empty() && _wait.front().id < id) _wait.pop_front();
  if (_wait.empty() || _wait.front().id != id) return;
  const Aimed p = _wait.front();
  _wait.pop_front();
  const double off = at - p.refresh;
  if (off > _period / 2) late(id);
  else if (off < -_period / 2) _lead = std::max(kLeast, std::min(_lead, p.lead + off / 2));  // a refresh too soon
  else in_time();
}

void FramePacer::dropped(uint64_t id) {
  while (!_wait.empty() && _wait.front().id < id) _wait.pop_front();
  if (_wait.empty() || _wait.front().id != id) return;
  _wait.pop_front();
  late(id);  // one goes up a refresh, so the next took its place because it was not there in time for its own
}

void FramePacer::forget() { *this = FramePacer(); }

}  // namespace kp::desk
