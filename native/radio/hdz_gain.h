// fpvDROID radio: the adapter's gain during an HDZero watch left to the app (Gain: Auto). kepyur's (rules.h
// GainControl, measured on the T4U: dsp/hdz/README.md "Gain").
//
// Analog FM has one size and only must not be clipped (gain_control.h). HDZero's OFDM is another matter: with too
// little gain a weak signal sits under the ADC's own noise (about 2.4 rms whatever the gain), with too much the
// receiver overloads (clean at rms 411, overloaded at 810, and an overloaded receiver limits near 1250, so the level it
// shows is never above the true one). So the gain follows the level of the samples (rms, 12-bit ADC units): every
// stretch of 100 ms outside kLow..kHigh moves it towards kTarget in whole dB, at most kUp up and kDown down. Every
// HDZero watch starts at kStart, and it goes no higher than kTop: from about 30 dB up the receiver's own noise grows
// with the gain (VTX off: 6.1 rms at 30 dB, 12 at 36, 41 at 47, against the ADC's 2.4), so more makes a weak signal
// no cleaner (at 36 dB the ADC's share costs it 0.2 dB; analog's Auto stops at 30: analog_gain.h), while the gain a
// weak signal or an empty channel runs up to (the receiver's 49.4 without kTop) is that much more to come down, the
// receiver overloaded meanwhile, when a strong signal comes back (overload from 29 dB with the VTX at 3 m). A stretch
// is summed bank by bank (HdzLevel); the gain's own is GainControl's, of the banks the chip took at the gain in use
// (their stamps), as an analog reading is.
//
// GainControl has it as the app's pick for an HDZero watch (gain_control.h: whose the gain is, is the same for both
// systems). The DSP thread's alone; plain values in and out, so that it is tested without an adapter.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <optional>

namespace kp {

class HdzGain {
public:
  static constexpr double kTarget = 150, kLow = 85, kHigh = 260;  // rms
  static constexpr double kUp = 6, kDown = 18;                    // dB per change
  static constexpr double kStart = 12;                            // dB, at the start of each watch
  static constexpr double kTop = 36;                              // dB, the most it goes to
  static constexpr double kStretchS = 0.1;                        // s of samples a reading takes

  // max_db: the receiver's top gain (wifi-sdr RxCaps::gain_max); kTop when that is more.
  explicit HdzGain(double max_db = 0) : _gain(std::min(kStart, max_db)), _max(std::min(kTop, max_db)) {}
  // One stretch's level; returns the gain to use from now on.
  double update(double rms) {
    if (rms >= kLow && rms <= kHigh) return _gain;
    const double want = 20 * std::log10(kTarget / std::max(rms, 1e-3));
    return _gain = std::clamp(_gain + std::round(std::clamp(want, -kDown, kUp)), 0.0, _max);
  }
  double gain() const { return _gain; }

private:
  double _gain, _max;
};

// HDZero's level a stretch at a time, summed bank by bank: each antenna's I^2 + Q^2 over every 16th sample (12-bit ADC
// units), until HdzGain::kStretchS of samples are in. The gain's (GainControl) and the status's (HdzWatch) are each
// one of these.
class HdzLevel {
public:
  // A bank's sums, each antenna's (B's 0 when it is not used), and its samples.
  struct Looked {
    double power_a = 0, power_b = 0;
    size_t samples = 0;
  };
  // A stretch's level: each antenna's rms. The gain follows the stronger, or that one would overload.
  struct Read {
    double a, b;
    double rms() const { return std::max(a, b); }
  };
  void add(const Looked &l) {
    _sum.power_a += l.power_a;
    _sum.power_b += l.power_b;
    _sum.samples += l.samples;
  }
  // The stretch, once kStretchS of samples of a stream of fs are in; the next one begins.
  std::optional<Read> stretch(double fs) {
    if (_sum.samples < HdzGain::kStretchS * fs) return std::nullopt;
    const double n = static_cast<double>(_sum.samples) / 16;
    const Read r{std::sqrt(_sum.power_a / n), std::sqrt(_sum.power_b / n)};
    _sum = {};
    return r;
  }
  void restart() { _sum = {}; }

private:
  Looked _sum;
};

}  // namespace kp
