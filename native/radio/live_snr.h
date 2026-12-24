// fpvDROID radio: the watched analog carrier's live SNR and where it is, from antenna A's samples as they came in.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "spectrum.h"

namespace kp {

// A spectrum of 12 ms of the stream twice a second, and what read_carrier reads in it. Its FFTs are spread evenly over
// those 12 ms, two a bank at 40 MS/s, one in eight of what would fit with half overlap. Those took longer than the
// stream does (MEASURED on an LG G7's Cortex-A75: 223 us of a bank's 205; now 12), so that twice a second the DSP
// thread, and the picture behind it, fell 5 ms back. The reading hardly minds: on 48 recordings, up to 100 readings
// each, it is on average -0.10 to +0.12 dB off that of all the FFTs, 0.12 to 0.38 dB rms, and that one itself moves 0.08
// to 1.13 dB rms when its 12 ms begin 2 ms later. Spread over a longer stretch it would be another reading: what is in
// the picture shapes the spectrum.
class LiveSnr {
 public:
  // Another stream, or a new watch of it: the first reading begins with the next bank.
  void restart() { *this = {}; }
  // A bank of the stream as its n 64-bit words, at fs, the carrier expected shift_hz from the stream's centre. With
  // the last bank of a stretch, its reading.
  std::optional<CarrierReading> bank(const uint8_t *words, size_t n, double fs, double shift_hz, int64_t t_ms);

 private:
  static constexpr int kN = 1024;
  void add(const uint8_t *words);  // kN words' spectrum
  std::array<float, kN> _power{};  // summed, bin 0 the stream's centre
  size_t _left = 0;                // samples of the stretch under way still to come; 0: none is
  int64_t _next_ms = 0;            // when the next one begins
};

}  // namespace kp
