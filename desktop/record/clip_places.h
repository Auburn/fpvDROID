// fpvDROID desktop: where a clip's pictures go in time. A clip has a constant rate, its standard's own (59.94 for
// NTSC), so that players and editors take it for what it is; the times the pictures were taken at say which place of
// that grid each one has. A picture that is missing leaves its place out, and the one before stands for as long.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace kp::desk {

class ClipPlaces {
public:
  explicit ClipPlaces(double hz) : _hz(hz) {}
  // The place of the next picture, taken at `ns` (steady clock): always after the one before's.
  // By the time since that one, not since the first: the camera's clock is not this computer's, and a thousandth of
  // difference would leave a place out, or fill two, every 17 seconds. The times are a millisecond or two uneven (they
  // are when the samples came over USB), so the one before stands where the last several say.
  int64_t next(int64_t ns) {
    const double at = double(ns) * 1e-9 * _hz;
    if (_place < 0) {
      _at = at;
      return _place = 0;
    }
    const int64_t steps = std::max<int64_t>(1, std::llround(at - _at));
    const double off = at - (_at + double(steps));
    _at = steps > 1 ? at : _at + 1 + off * kFollow;
    return _place += steps;
  }

private:
  static constexpr double kFollow = 0.1;
  const double _hz;
  int64_t _place = -1;
  double _at = 0;  // when the picture before was taken, in places
};

}  // namespace kp::desk
