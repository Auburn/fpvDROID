// fpvDROID desktop: is the computer keeping up with the watch. See keeping_up.h.
#include "keeping_up.h"

#include <cinttypes>
#include <cstdio>

namespace kp::desk {

bool KeepingUp::update(const RadioStatus &st, bool watching, int64_t now_ms) {
  const int64_t queued = st.queue_dropped + st.decode_dropped;
  if (_opened) _opened = false, _begun_at = now_ms + kStartMs;
  const bool full = watching && ((queued > _queued_seen && now_ms >= _begun_at) || st.load > kFullLoad);
  if (full) _held_until = now_ms + kHoldMs;
  if (full || !_behind) _demod_filled = st.demod_busiest;
  _queued_seen = queued;
  const bool behind = watching && (now_ms < _held_until || st.late_busy >= kLateBlocks);
  if (behind != _behind) {
    _behind = behind;
    char line[200];
    std::snprintf(line, sizeof line,
                  "can't keep up: advice %s (busier thread %.0f%%, lost in the app's queues %" PRId64
                  ", by the adapter's stream while busy lately %" PRId64 ")",
                  behind ? "up" : "down", st.load * 100, queued, st.late_busy);
    if (_log) _log(line);
  }
  return behind;
}

}  // namespace kp::desk
