// The channel of one antenna as the equalizer's gains (FrontEnd::equalize_symbol), from its scattered pilots:
// kepyur's estimate, with the comb carrier next to the adapter's DC taken from its neighbours and, in the narrow band,
// the rotations unwrapped along the channel's mean turn, and the adapter's DC filter taken out of the carriers near it
// (fpvDROID's: docs/development.md, HDZero, "The adapter's DC").
#pragma once
#include <algorithm>

#include "band.h"

namespace hdz {

// The adapter's DC filter (the 8812BU's DC canceller): a high pass of one pole at the samples' 0 Hz, which a carrier u
// carriers from it (u = c - dc) gets as H = j u / (q + j u), q being the filter's corner in carriers. It turns the
// carriers next to the DC by up to 90 degrees, the two sides opposite ways, and takes their power: one carrier away (26
// kHz in the wide band) about 3 dB and 45 degrees at the corner measured at 0 dB of gain. The scattered pilots are 8
// carriers apart, too far apart to show it. Undone by 1 / H = 1 - j q / u, held to kNotchMost in size: nearer the DC
// than q / kNotchMost the filter has taken nearly all of the carrier, and what is left is mostly noise.
constexpr float kNotchMost = 3;  // |1 / H| at most sqrt(10): 10 dB
// Carriers either side of the DC it is undone on: farther out it turns a carrier by under q / 64, about 1.5 degrees at
// the measured corner in the narrow band (1.7 carriers; 1.1 in the wide)
constexpr float kNotchReach = 64;
// The corner: 28 kHz, MEASURED at 0 dB of gain with an RF probe (2026-12-18 and 19: an HDZero VTX on R5 beside the
// adapter, tuned 5805 MHz against 5800, the PSD's window in the one-pole fit): 27 to 30 kHz on both paths, the same on
// the raw ADC samples as after the receive chain and at every RF width (the filter is in the analog chain).
constexpr double kDcCornerHz = 28e3;
// 1 / H's imaginary part for a carrier u carriers from the DC (its real part is 1), the corner q carriers (q > 0)
inline float notch_undo(float u, float q) { return -std::clamp(q / u, -kNotchMost, kNotchMost); }

// From the scattered pilots' sums over the channel window (per comb carrier: h2, the pilots squared, summed, and cnt,
// how many), in `band`, the samples' 0 Hz (the adapter's DC) at carrier dc of it (EqIn::dc), the DC filter's corner q
// carriers (0: not taken out). Per comb carrier: amp (113, the last repeated) and the rotation (ur, ui), of the channel
// without the DC filter; per carrier of the band (8 per comb gap, 896): g = exp(-i rot) / amplitude, with the DC filter
// taken out, and with a2 (or null) the amplitude squared, without the filter too (it is the same on both antennas'
// carriers, at the one DC their shared synthesizer gives them, so it would not move the weights between them).
// (Separate arrays, not one struct of them: clang vectorises the a2 loop only where it can check them apart.)
void channel_gain(const float *h2r, const float *h2i, const float *cnt, float dc, float q, Band band, float *amp,
                  float *ur, float *ui, float *g_re, float *g_im, float *a2);

}  // namespace hdz
