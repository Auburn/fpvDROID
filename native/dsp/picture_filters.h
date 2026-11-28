// fpvDROID decoder: the luma and colour paths behind the pulse tracking. Every sample of discriminator output
// (MHz) goes into the sample rings one of two ways:
//  - through the notch chain (PAL, and NTSC with the comb filter off): brightness through a 3 MHz low-pass (two
//    sections) and a notch at the
//    subcarrier (rings ~4 px after every edge); colour mixed down by a free-running oscillator at the nominal
//    subcarrier, whose phase belongs to the absolute sample index (burst and picture share it), then a 4th-order
//    Butterworth low-pass at 1.2 MHz (U/V bandwidth) for each of U and V;
//  - as it is (NTSC with the comb filter, PictureOpts::comb: set_raw): the whole-line separator makes each
//    line's brightness and colour itself, a line at a time (line_separator.h).
#pragma once
#include <complex>
#include <cstddef>
#include <cstdint>

#include "biquad.h"
#include "rings.h"
#include "video.h"

namespace kp {

class PictureFilters {
public:
  PictureFilters(double fs, bool colour);
  void set_std(const VideoStd &s);
  // No chain: the discriminator's output goes into R.luma as it is, for the whole-line separator and for the
  // levels' means, and nothing into the colour ring.
  void set_raw(bool raw) { _raw = raw; }
  // The next cnt samples into the rings; R.n moves on by cnt.
  void run(SampleRings &R, const float *d, size_t cnt);
  // The notch chain's chroma filter delay minus its luma filter delay, samples (aligned by hand: 0.21 us).
  double cdel() const { return 0.21e-6 * _fs; }

private:
  void filter_notch(SampleRings &R, const float *d, size_t cnt);

  double _fs;
  bool _colour;       // DecoderOpts::colour
  bool _raw = false;  // set_raw
  Biquad _lp_luma, _lp_luma2, _luma_notch;  // brightness
  Biquad _cl_r1, _cl_r2, _cl_i1, _cl_i2;    // colour
  std::complex<float> _lo{1, 0}, _lo_step{1, 0};
};

}  // namespace kp
