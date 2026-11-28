// fpvDROID radio: the adapter's gain while the user leaves it to the app ("Auto").
//
// The chip's own gain control is made for Wi-Fi frames. With it on, the chip's frame detector takes an FM video
// signal for the start of a frame about once a line: the gain steps (up to some 13 dB, for 12 us, and back;
// thousands of times a second). Each step leaves an offset behind the chip's DC filter, decaying over some 4 us at
// the stream's zero frequency. Where the signal is no larger than that offset the discriminator follows the offset
// in place of the signal: black streaks across the picture (at 20 MS/s the stream's zero frequency is under
// blanking). Where it is larger the steps are noise in the picture. And the stepping buys nothing: an FM signal has
// one size and only must not be clipped, and it stands as far over the noise in the chip's idle gain as in the
// raised one (measured in both states of the same recordings).
//
// So Auto is a fixed gain with the frame detector off, like Manual, and this picks it:
//   kHigh  the gain the chip idles at with its own control on (IGI 0x40, what wifi-sdr's bring-up leaves; with no
//          signal the stream has the same size, 29 counts, under the chip's control and under this): weak signals
//          have been received with it all along.
//   kLow   the chip's least, while the stream is clipped at kHigh (a transmitter a metre or two away).
// Clipped is read from the samples' shape, sum(I^4 + Q^4) / sum((I^2 + Q^2)^2): 3/4 for a signal of one size at any
// phase, and for noise; less once I and Q are cut off at a limit and the round carrier turns into a square. Where
// the chip's limits are need not be known (they differ from gain to gain). On recordings: clipped ones read
// 0.67-0.70, the others 0.749-0.78.
// Back up to kHigh once the stream, as kHigh would show it, has stayed under kMargin of the size it was clipped at
// for kUpMs. A step up that is clipped again within kBounceMs halves the margin for the next one.
//
// A change of gain must not cost picture: the radio has it written to the chip while the stream runs (one register
// for each antenna: wifi-sdr's StreamCfg::live_igi in fpvDROID's patch), never by starting the stream again, which
// would drop 150 ms of samples. What a change does show is the line it falls in, for a few microseconds (one
// step's offset, as above). That is why the times below are short.
//
// The stream's size with no signal, for scale (Pixel 8 Pro, 20 MS/s, counts rms, with the stream's own DC line of
// about 10 in it): 0 dB 10, 5 dB 12.5, 10 dB 20, 15 dB 29, 20 dB 57, 30 dB 128, 40 dB 393.
//
// The clock is the caller's, in ms of one steady clock. One thread (the DSP thread).
#pragma once
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>

namespace kp {

class GainControl {
public:
  static constexpr double kHigh = 15, kLow = 0;  // dB on wifi-sdr's scale (RxSettings::gain_db)
  // A clipped stream has its gain down a tenth of a second on, and gets it back under half a second after there is
  // room.
  static constexpr int64_t kWindowMs = 50;       // a reading of the stream (125,000 samples looked at, at 20 MS/s)
  static constexpr int kClippedWindows = 2;      // clipped readings in a row before the gain goes down
  static constexpr int64_t kUpMs = 400, kBounceMs = 5000;
  static constexpr int64_t kSettleMs = 100;      // after a change nothing is read: samples from before it are on their
                                                 // way, and the chip may take a few tries to have the new gain
  static constexpr float kClipped = -0.01f;      // the shape, less 3/4: clipped under this ...
  static constexpr float kClipSize = 250;        // ... on a stream at least this large (counts rms)
  static constexpr float kMargin = 0.5f, kMinMargin = 0.125f;
  static constexpr int kStride = 8;              // every so many samples are looked at

  // A new carrier: kHigh again, and nothing known about where it clips.
  void reset() { *this = GainControl(); }
  double gain_db() const { return _low ? kLow : kHigh; }
  // The last reading: the shape less 3/4, and the stream's size (counts rms).
  float shape() const { return _shape; }
  float size() const { return _size; }

  // n samples of the watched stream as the chip gave them (either path), taken at t_ms. True: gain_db() has
  // changed, and the radio is to be tuned again with it.
  bool watch(const std::complex<float> *iq, size_t n, int64_t t_ms) {
    if (t_ms < _settle_ms) return false;
    if (_t0 < 0) _t0 = t_ms;
    float s4 = 0, p2 = 0, pw = 0;
    for (size_t i = 0; i < n; i += kStride) {
      const float a = iq[i].real() * iq[i].real(), b = iq[i].imag() * iq[i].imag();
      s4 += a * a + b * b;
      p2 += (a + b) * (a + b);
      pw += a + b;
    }
    _s4 += s4;
    _p2 += p2;
    _pw += pw;
    _n += (n + kStride - 1) / kStride;
    if (t_ms - _t0 < kWindowMs) return false;
    _shape = _p2 > 0 ? static_cast<float>(_s4 / _p2) - 0.75f : 0.f;
    _size = _n ? static_cast<float>(std::sqrt(_pw / static_cast<double>(_n))) : 0.f;
    const bool clipped = _shape < kClipped && _size > kClipSize;
    next_window(t_ms);
    if (!_low) {
      _clipped_n = clipped ? _clipped_n + 1 : 0;
      if (_clipped_n < kClippedWindows) return false;
      if (_up_ms >= 0 && t_ms - _up_ms < kBounceMs) _margin = std::max(_margin * 0.5f, kMinMargin);
      _clip_size = _size;
      _low = true;
      changed(t_ms);
      return true;
    }
    static const float ratio = static_cast<float>(std::pow(10.0, (kHigh - kLow) / 20));
    _calm_n = !clipped && _size * ratio < _margin * _clip_size ? _calm_n + 1 : 0;
    if (_calm_n < kUpMs / kWindowMs) return false;
    _low = false;
    _up_ms = t_ms;
    changed(t_ms);
    return true;
  }

private:
  void next_window(int64_t t_ms) {
    _s4 = _p2 = _pw = 0;
    _n = 0;
    _t0 = t_ms;
  }
  void changed(int64_t t_ms) {
    _settle_ms = t_ms + kSettleMs;
    _clipped_n = _calm_n = 0;
    next_window(-1);
  }

  bool _low = false;
  double _s4 = 0, _p2 = 0, _pw = 0;  // the reading under way
  size_t _n = 0;
  int64_t _t0 = -1;         // when it began (< 0: with the next samples)
  int64_t _settle_ms = 0;   // nothing is read before this
  int64_t _up_ms = -1;      // when the gain last went up (< 0: never)
  int _clipped_n = 0, _calm_n = 0;
  float _clip_size = 0;     // the stream's size at kHigh when it was found clipped
  float _margin = kMargin;
  float _shape = 0, _size = 0;
};

}  // namespace kp
