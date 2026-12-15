#include "frame_gate.h"

namespace kp {

void FrameGate::frame(const Frame &f) {
  if (_left.load(std::memory_order_relaxed) > 0) {  // in a picture that is hidden: counted once it has finished
    if (f.finished()) {
      _left--;
      _hidden++;
    }
    return;
  }
  _out(f);
  // With strip delivery, several callbacks make one picture. Count only its final strip,
  // matching hidden() which counts completed pictures rather than strip callbacks.
  if (f.finished()) _forwarded.fetch_add(1, std::memory_order_relaxed);
}

void FrameGate::gap(int64_t now_ms) {
  if (!_on || now_ms - _last_ms < kEveryMs) return;
  _left = kFrames;
  _last_ms = now_ms;
}

void FrameGate::reset() {
  _left = 0;
  _hidden = 0;
  _forwarded = 0;
}

}  // namespace kp
