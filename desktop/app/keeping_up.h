// fpvDROID desktop: is the computer keeping up with the watch: what brings up the overload advice
// (Txt::overload_advice), from one status poll to the next. The Android app's KeepingUp.kt.
//
// The app's own processing says no at once, and for kHoldMs after: a block lost in the queue behind the USB link or
// before the decoder, or a processing thread over kFullLoad of its time. Blocks the adapter's stream gave up on say no
// while the radio counts kLateBlocks of them lost lately with a processing thread busy (RadioStatus::late_busy). Ones
// lost with the processing idle are the adapter's link stalling by itself, which nothing the advice names would help:
// they are only counted on the Signal tab.
//
// Not on the phone: blocks lost in the first moments after the radio was opened say nothing. MEASURED on Windows, in one
// start of a dozen: the threads that process them began 0.4 s late, as a new thread waits while the graphics card's
// libraries are loaded, on a computer that had 16 % to do.
#pragma once
#include <cstdint>
#include <functional>
#include <string>

#include "radio_status.h"

namespace kp::desk {

class KeepingUp {
public:
  static constexpr int64_t kLateBlocks = 3;
  static constexpr double kFullLoad = 0.95;
  static constexpr int64_t kHoldMs = 5000;
  static constexpr int64_t kStartMs = 2000;

  // Each change of the answer goes to log, with the figures it went by.
  explicit KeepingUp(std::function<void(const std::string &)> log) : _log(std::move(log)) {}

  void radio_up() { _queued_seen = 0, _opened = true; }  // it was opened anew: its queues count from 0 again
  // Whether the computer is falling behind, after the radio said st. now_ms: of any one clock that only goes forward.
  bool update(const RadioStatus &st, bool watching, int64_t now_ms);
  // Whether it was the thread that demodulates which was full when it last fell behind: what the advice goes by for as
  // long as it is up, though the weak signal that filled it is gone.
  bool demod_filled() const { return _demod_filled; }

private:
  std::function<void(const std::string &)> _log;
  int64_t _queued_seen = 0;  // the queues' count of lost blocks at the last poll
  bool _opened = false;      // ... and it has been opened since
  int64_t _begun_at = INT64_MIN, _held_until = INT64_MIN;
  bool _behind = false;  // the answer at the last poll
  bool _demod_filled = false;
};

}  // namespace kp::desk
