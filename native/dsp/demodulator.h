// fpvDROID front end, demod()'s half (FrontEnd, video.h): the stream's samples in, the discriminator's output (MHz) out.
// One of two, by the stream's rate. A USB 2 link's is folded, and the unfolder's (unfold.h). Any other goes through the
// mixer, at 40 MS/s the halfband, the channel filter while it is in, a weak signal's carrier followed, the discriminator:
// written once (demodulator.cpp), for either arithmetic (lanes.h), 32-bit floats on any machine, or 16-bit ones on an
// arm64 core that has them (DecoderOpts::half_floats), eight to a NEON register where the others are four.
#pragma once

#include <cstddef>
#include <memory>

#include "demodulated.h"
#include "iq_block.h"

namespace kp {

class ChannelFilter;

class Demodulator {
public:
  // The rate of its output, for a stream of the rate fs_in.
  static double rate(double fs_in);
  // shift_hz: the carrier, from the stream's centre. half: in 16-bit floats, where the core has them. chan: the channel
  // filter (null: none, and no carrier is followed; a folded stream has none).
  static std::unique_ptr<Demodulator> make(double fs_in, double shift_hz, bool half, ChannelFilter *chan);
  virtual ~Demodulator() = default;

  // FrontEnd::demod(). period: of the lines by which a weak signal's carrier is to be followed, samples of the output
  // (0: it is not).
  virtual void demod(const IqSamples &x, Demodulated &out, const StreamCut &cut, float period) = 0;
  // FrontEnd's of the same names
  virtual bool takes_halves() const = 0;
  virtual size_t outputs(size_t n) const = 0;
  virtual Demodulated::Stretch reached(size_t from, size_t to) const = 0;
  virtual double late_s() const = 0;
};

}  // namespace kp
