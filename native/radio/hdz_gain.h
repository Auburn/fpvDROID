// fpvDROID radio: the adapter's gain during an HDZero watch left to the app (Gain: Auto). kepyur's (rules.h
// GainControl, measured on the T4U: dsp/hdz/README.md "Gain").
//
// Analog FM has one size and only must not be clipped (gain_control.h). HDZero's OFDM is another matter: with too
// little gain a weak signal sits under the ADC's own noise (about 2.4 rms whatever the gain), with too much the
// receiver overloads (clean at rms 411, overloaded at 810, and an overloaded receiver limits near 1250, so the level it
// shows is never above the true one). So the gain follows the level of the samples (rms, 12-bit ADC units): every
// stretch of 100 ms outside kLow..kHigh moves it towards kTarget in whole dB, at most kUp up and kDown down. Every
// HDZero watch starts at kStart. Which stretches are read is GainControl's: only one the chip took wholly at the gain
// in use (its banks' stamps), so not the one a change falls in, nor any while the chip has not taken it.
//
// GainControl has it as the app's pick for an HDZero watch (gain_control.h: whose the gain is, is the same for both
// systems). The DSP thread's alone; plain values in and out, so that it is tested without an adapter.
#pragma once
#include <algorithm>
#include <cmath>

namespace kp {

class HdzGain {
public:
  static constexpr double kTarget = 150, kLow = 85, kHigh = 260;  // rms
  static constexpr double kUp = 6, kDown = 18;                    // dB per change
  static constexpr double kStart = 12;                            // dB, at the start of each watch
  static constexpr double kStretchS = 0.1;                        // s of samples a reading takes

  // max_db: the receiver's top gain (wifi-sdr RxCaps::gain_max).
  explicit HdzGain(double max_db = 0) : _gain(std::min(kStart, max_db)), _max(max_db) {}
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

}  // namespace kp
