// fpvDROID radio: the MT7921AU's mutes, bridged. With a strong transmitter near, the chip stops its I/Q for moments: the
// last sample stands for a few, then come exact zeros, 7 of them or 53 (0.2 and 1.3 us at 40 MS/s), and a few samples of
// ringing. MEASURED (an EDUP AX3000, a VTX within a metre, 2026-12-26): 25,000 a second, 1.3% of the samples, a white
// dash in the picture each; none in a recording a third as strong. One of the
// chip's bits turns most of it off (patches/birriasdr-0002-no-mutes.patch); this is for what is left.
//
// An FM signal's amplitude is steady and its frequency moves little in so short a time: across a mute the phase is
// turned on from the frequency before it to the one after, to meet the sample there. On that recording the decoder's
// locked lines went from 79% to 97%.
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace kp {

class MuteRepair {
public:
  static constexpr size_t kMin = 3;       // so many zeros in a row are a mute: noise has one now and then
  static constexpr size_t kLongest = 128; // a longer one is left as it came
  static constexpr size_t kAhead = 160;   // a mute is looked at once so many samples from its start on are here

  void restart() { _iq.clear(), _at = _looked = 0; }
  // n more samples (I, Q). The ones now done, in order: *out, their number returned; good until the next call.
  size_t push(const int16_t *iq, size_t n, const int16_t **out);
  uint64_t mutes() const { return _mutes; }

private:
  static constexpr size_t kBefore = 32;  // a bridge changes, and looks at, fewer samples than this before the zeros
  bool zero(size_t i) const { return !_iq[2 * i] && !_iq[2 * i + 1]; }
  size_t end_of(size_t from) const;
  void bridge(size_t from, size_t to);

  // [0, _at) is given out, [_at, _looked) is done but may still be changed by a mute after it, the rest is to be seen
  std::vector<int16_t> _iq;
  size_t _at = 0, _looked = 0;
  uint64_t _mutes = 0;
};

}  // namespace kp
