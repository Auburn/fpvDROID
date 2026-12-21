// fpvDROID front end: the 40 MS/s mixer and halfband in 16-bit floats (half.h), for a core that has the arithmetic
// (DecoderOpts::half_floats). As demod()'s 32-bit ones (demod.cpp): the same layout of the even and the odd places,
// the same _phase; eight samples to a NEON register where 32-bit floats are four. The samples come in as 32-bit floats
// (the radio's, in ADC steps: 2048 at full scale) or 16-bit ones (the combiner's, in the same), and a 16-bit float keeps each to 1 part in 2048, about what the
// ADC itself resolves; the largest of the sums made of them (the channel filter adds two of the halfband's outputs
// before it multiplies) stays more than ten times under the 65504 a 16-bit float holds. The output stays 16-bit, for
// the channel filter's 16-bit run (ChannelFilter::run16) and the 16-bit discriminator (demod.cpp: discriminate16),
// which writes 32-bit floats.
// Built on arm64 only: elsewhere a FrontEnd never makes one.
#pragma once

#include <cstdint>
#include <vector>

#include "channel_filter.h"
#include "video.h"

namespace kp {

class FrontEnd::HalfMixer {
public:
  // h: the halfband's kHb taps
  explicit HalfMixer(const float *h);
  // The mixer's table for bringing hz to 0 (FrontEnd::tune's step^i, i < kTab), split into its even and odd places as
  // 16-bit floats, each rounded once from the double (not from FrontEnd's 32-bit table, which would round it twice).
  void tune(double hz, double fs_in);
  // One chunk of m samples (m <= kTab), less (dr, di) and turned by (pr, pi) step^i, through the mixer and the
  // halfband, from `phase` (FrontEnd::_phase, moved on for the next chunk); tr, ti: the 32-bit table, for the samples
  // the vectors leave over. Returns the outputs, at r() and i() after the channel filter's room.
  // in: FromFloats or FromHalves (demod.cpp).
  template <class In>
  int run(In in, int m, int &phase, float dr, float di, float pr, float pi, const float *tr, const float *ti);
  // The halfband's output: kRoom places in front (for ChannelFilter::run16), the chunk's outputs, and room after them
  // for what run16 reads past the chunk.
  static constexpr int kRoom = ChannelFilter::kHistory;
  // The mixer makes the samples this much smaller, so that the discriminator's products of two of them are 16-bit
  // floats: of a carrier at the ADC's full scale (2048 on I and on Q) 8192, and of one a quarter of an ADC step
  // large still 2^-14, the smallest a 16-bit float holds with all its bits. (A power of two: no bit of a sample
  // changes.)
  static constexpr float kScale = 1.f / 32;
  uint16_t *r() { return _yr.data(); }
  uint16_t *i() { return _yi.data(); }

private:
  static constexpr int kEven = kHb / 2 + 1;  // the halfband's taps at its even places
  uint16_t _h[kEven];
  // The mixed samples at the even and the odd places (the odd ones halved), each with kHb / 2 of history in front
  std::vector<uint16_t> _er, _ei, _cr, _ci;
  // The table's even and odd places (its entries 2 p and 2 p + 1)
  std::vector<uint16_t> _te_r, _te_i, _to_r, _to_i;
  std::vector<uint16_t> _yr, _yi;
};

}  // namespace kp
