// The channel of one antenna as the equalizer's gains (FrontEnd::equalize_symbol), from its scattered pilots.
//
// Every eighth carrier of the band (-444, -436 ... 444: the comb, 112 carriers) carries a scattered pilot in one symbol
// of four. A pilot is the same in every symbol that carries it: +-kPilotSize, by pilot_sign. So the pilots, their signs
// taken off, are the channel itself plus noise, and their mean over the symbols around the one equalized is the
// channel there: its size, its phase and which way up it is. (kepyur's estimate, and this one's until 2026-12-22, took
// the signs for unknown: it averaged the pilots squared and unwrapped the roots along the band. Where the channel had a
// notch, or turned fast, the wrong root turned every carrier from there on by 180 degrees; and a vote of the continual
// pilots had to say for each half of the band which way up it was.)
//
// MEASURED (docs/development.md, HDZero, "The scattered pilots"): the signs and the size are the same on the recordings
// of two VTXs and in 720p60, 1080p30, 540p90, 540p90 crop and the narrow band's 540p60.
#pragma once
#include <array>
#include <cmath>
#include <complex>
#include <span>

#include "tables.h"

namespace hdz {

// The pilots' size against the picture cells' mean (root mean square). (MEASURED: 1.324 to 1.336.)
inline constexpr float kPilotSize = 4.0f / 3;

// Their signs, by carrier from -444 on: the pseudo-random sequence s[c] = s[c - 2] ^ s[c - 11] (1: negative), DVB-T's
// pilots' sequence. The scattered pilots have every eighth of it, the continual ones (tables.h PILOTS) theirs.
inline constexpr std::array<float, kBand> kPilotSign = [] {
  std::array<bool, kBand> s{0, 1, 0, 1, 0, 1, 1, 0, 0, 0, 1};
  for (size_t c = 11; c < s.size(); c++) s[c] = s[c - 2] != s[c - 11];
  std::array<float, kBand> sign{};
  for (size_t c = 0; c < s.size(); c++) sign[c] = s[c] ? -1.0f : 1.0f;
  return sign;
}();

// A symbol whose scattered pilots count: its band, carriers -444 to 444, and the quarter of the comb they are on (comb
// carriers ph, ph + 4 ...).
struct PilotSymbol {
  const std::complex<float> *band;
  int ph;
};

// Of the band's carriers from -444 on (8 per comb gap; the last 7 are past the band):
struct Channel {
  static constexpr int N = 896;
  float g_re[N], g_im[N];  // what a carrier is multiplied by to be the cell sent, the cells' mean power being 1
  float a2[N];             // the channel's power there, as the pilots have it (kPilotSize^2 of the cells')
  float power;             // its mean over the comb carriers; 0: none (channel_gain)
};

// Whether an empty carrier, k, tells what the noise is on the others: not one within `apart` carriers of the samples' 0 Hz
// (dc, as a carrier). What the adapter adds after its DC filter is made up to 9 times as large there as the filter is
// undone (resample.h): MEASURED on two phones with nothing on air, the DC's carrier has 4 to 18 dB more noise than the
// rest, and the FFT's window has some of it on those beside it. On a channel tuned without a shift (R2 and R7) it is in
// the band's empty centre.
inline constexpr double kNearDc = 3;
inline bool tells_noise(int k, double dc, double apart = kNearDc) { return std::abs(k - dc) >= apart; }

// The channel from the pilots of `symbols`: those received of the symbols around the ones it is for. dc: where the
// samples' 0 Hz, the adapter's DC, is among the carriers (EqIn::dc). When too few were received to have two comb carriers
// next to each other, power and a2 are 0 and the gains stay the last ones: the symbols they are for are noise.
void channel_gain(std::span<const PilotSymbol> symbols, float dc, Channel &out);

}  // namespace hdz
