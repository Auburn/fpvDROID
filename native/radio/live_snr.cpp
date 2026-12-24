// fpvDROID radio: the live SNR. See live_snr.h.
#include "live_snr.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "bank_paths.h"
#include "hdz/fft.h"
#include "scan.h"

namespace kp {

namespace {
constexpr double kStretch = 0.012;      // s of the stream a reading is of
constexpr double kStep = 4096 / 40e6;   // s from one FFT to the next
constexpr int64_t kEveryMs = 500;       // from a reading to the start of the next
constexpr double kSpan = 8e6;           // +- span the BW20 RX filter passes flat (-3 dB at ~9.2 MHz)
}  // namespace

std::optional<CarrierReading> LiveSnr::bank(const uint8_t *words, size_t n, double fs, double shift_hz, int64_t t_ms) {
  if (!_left) {
    if (t_ms < _next_ms) return {};
    _left = static_cast<size_t>(kStretch * fs);
    _power.fill(0);
  }
  const size_t step = static_cast<size_t>(std::lround(kStep * fs));
  for (size_t i = 0; i + kN <= n; i += step) add(words + 8 * i);
  _left -= std::min(_left, n);
  if (_left) return {};
  _next_ms = t_ms + kEveryMs;
  std::vector<float> db(kN);
  for (size_t k = 0; k < kN; k++) db[k] = 10 * std::log10(_power[(k + kN / 2) % kN] + 1e-20f);
  // Around the carrier (at shift_hz: beside the centre with off-centre tuning), within the band the RX filter
  // passes: the BW40 DFIR's +-ScanPlan::kEdge at 40 MS/s, the BW20 set's +-kSpan at 20 MS/s.
  const double span = std::min(kSpan, 0.4 * fs);
  return read_carrier(db, fs, shift_hz, span, fs >= 40e6 ? ScanPlan::kEdge : span);
}

void LiveSnr::add(const uint8_t *words) {
  static const std::vector<float> window = hann(kN);
  cf x[kN];
  unpack_path(0, words, kN, x);
  float re[kN], im[kN], tr[kN], ti[kN];
  const float *w = window.data();
  for (int k = 0; k < kN; k++) re[k] = x[k].real() * w[k], im[k] = x[k].imag() * w[k];
  hdz::fft1024(re, im, tr, ti);
  for (int k = 0; k < kN; k++) _power[k] += tr[k] * tr[k] + ti[k] * ti[k];
}

}  // namespace kp
