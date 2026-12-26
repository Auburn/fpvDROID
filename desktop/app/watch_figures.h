// fpvDROID desktop: the figures of a watch for the info beside the picture (WatchInfo), from one status poll to the
// next: those that are a share or a mean of the last moments are worked out here. The Android app's WatchInfo.kt,
// without the phone's battery and heat. Times are ms of any one clock that only goes forward.
#pragma once
#include <cstdint>
#include <deque>
#include <optional>
#include <string>

#include "radio_status.h"
#include "state.h"

namespace kp::desk {

// Where each figure turns amber (Low) and red (Bad). A figure with no level here is never coloured.
namespace levels {
// Of an analog picture's lines, those that found their sync, %: a weak one is still held under half.
inline constexpr int kLockLow = 90, kLockBad = 50;
// Of an HDZero picture's blocks, those received corrupt: from 1 in 100, a weak signal's; 1 in 10: its hiding holds
// parts of the picture for frames.
inline constexpr double kCorruptLow = 0.01, kCorruptBad = 0.10;
// Of the adapter's blocks, those that came over USB, %: one in a hundred lost tears the picture.
inline constexpr int kUsbLow = 99, kUsbBad = 95;
// The busiest processing thread, %: at kLoadBad the computer can't keep up (KeepingUp::kFullLoad).
inline constexpr int kLoadLow = 85, kLoadBad = 95;
// The VTX this far off its channel, MHz: a weak signal so far off the tuning is hard to lock.
inline constexpr double kOffsetLow = 2.0;

Level lock(int percent);
Level corrupt(double share);
Level usb(int percent);
Level load(int percent);
Level offset(double mhz);
}  // namespace levels

// Of two counts that only rise, the first one's share (0..1) of what the last window_ms added to both. A count that has
// gone down is a new counter (the adapter opened again, another watch), and counts not heard of for longer than the
// window have not been followed: either way it starts over.
class RecentShare {
public:
  explicit RecentShare(int64_t window_ms) : _window(window_ms) {}
  void clear() { _seen.clear(); }
  // After the counts stood at `first` and `second` at now_ms. None: nothing to measure from, or nothing added.
  std::optional<double> update(int64_t first, int64_t second, int64_t now_ms);

private:
  struct Seen {
    int64_t at, first, second;
  };
  int64_t _window;
  std::deque<Seen> _seen;
};

// The mean of what a figure was at each poll of the last window_ms where it had one; none: none in the window.
class RecentMean {
public:
  explicit RecentMean(int64_t window_ms) : _window(window_ms) {}
  void clear() { _seen.clear(); }
  std::optional<double> update(std::optional<double> value, int64_t now_ms);

private:
  struct Seen {
    int64_t at;
    double value;
  };
  int64_t _window;
  std::deque<Seen> _seen;
};

class WatchFigures {
public:
  // Long enough to be steady on a figure polled four times a second, short enough to follow a fade.
  static constexpr int64_t kWindowMs = 2000;

  // No watch: what was counted before says nothing of what comes. (Another channel clears them itself.)
  void clear();
  // The figures of the watch on `channel` ("": on none) at mhz, after the radio said st.
  WatchInfo update(const RadioStatus &st, const std::string &channel, int mhz, int64_t now_ms);

private:
  RecentShare _usb{kWindowMs}, _corrupt{kWindowMs};
  RecentMean _lock{kWindowMs}, _offset{kWindowMs};
  int _mhz = 0;  // what they were counted for (0: nothing)
  bool _hdzero = false;
};

}  // namespace kp::desk
