// fpvDROID front end: the channel filter (DecoderOpts::channel_filter). The stream has no filter of its own
// narrower than its sample rate: at 20 MS/s close to 20 MHz of noise reach the discriminator, and an FM picture
// needs about 10 dB of carrier over that noise before it is free of sparkles (below that it loses contrast as
// well). The signal itself is narrower. So while the decoder finds the sync noisy (its depth less than kOn times
// its noise; until it is more than kOff times with the filter in: sync_noise.h), the stream goes
// through a low-pass kDepths sync depths wide around the middle of the signal's swing, sync tip to white, as the
// decoder has them from better times. In within a tenth of a second, out only when the sync has been clean for
// about a second: a signal at the edge, its sync now noisy and now clean, would have the filter in and out as
// often, and each change shows in the picture. That width is what recordings of three transmitters with noise added came
// out best with, each against its own pictures without the noise: +0.3 to +1.3 dB of picture with the carrier
// 12 dB over the noise, +2 to +4.5 dB at 3 to 6 dB, and four lines in five finding their hsync where half did.
// Narrower than the swing and the picture breaks up; on a clean signal the filter costs fine detail, so it is out
// then. Out, the stream is only delayed by as much as the filter delays it, so that the picture does not step
// sideways when it comes in. (What it does to the colour is undone in the picture: filter_colour.h.)
//
// How wide goes by the transmitter's sync depth, and a signal that is weak from the start never shows it: its levels
// are pulled towards the middle of the band, and the depth they give is too shallow by as much. Through a filter
// sized by that, the sync tip lies on the filter's far slope (a transmitter whose tip was 4.3 MHz under the carrier,
// its depth read as 1.0 to 1.4 MHz: 7 to 8 MHz wide, the tip 10 dB down), the noise takes it over, and it reads as
// grey; the back porch behind it is then the lowest 4.7 us of the line, and the line grid went there: every line
// drawn 4.7 us late, the picture 63 pixels to the left. The spectrum shows the tip where it is, whatever the noise:
// the carrier stays at the tip for 7 % of every line, a hump of its own over the noise at the low end of where the
// carrier goes (look, span). The filter is made at least wide enough to reach that (steer).
//
// Two sides, as the front end has two (FrontEnd::demod, decode), each on its own thread: decode()'s says what is
// wanted (steer), demod()'s does it (retune, run) and looks at the spectrum (look). What is wanted, and what the
// spectrum shows, cross from the one to the other whole.
#pragma once
#include <atomic>
#include <complex>
#include <cstdint>
#include <memory>
#include <vector>

#include "sync_noise.h"

namespace kp {

class Fft;

class ChannelFilter {
public:
  static constexpr int kTaps = 23;
  static constexpr int kHistory = kTaps - 1;  // samples of the stream that run() wants room for ahead of a chunk

  // fs: the stream's sample rate where the filter sits (just ahead of the discriminator). always_in: in whatever
  // the sync's noise, as soon as there are levels to put it by (DecoderOpts::channel_filter_in: for the bench)
  explicit ChannelFilter(double fs, bool always_in = false);
  ~ChannelFilter();

  // A filter: how wide (MHz; 0: out), and its middle, MHz above the carrier.
  struct Shape {
    float width = 0, centre = 0;
  };
  // The taps of one `width` MHz wide at the sample rate fs: a windowed-sinc low-pass, the same from either end.
  static void taps(float width, double fs, float h[kTaps]);

  // ---- decode()'s side ----
  // The sync as the decoder has it.
  struct Sync {
    bool acquiring;    // there is no lock
    float snr;         // the sync depth over its noise (sync_noise.h; 0: not known)
    float tip, blank;  // the levels, MHz of discriminator output, the signal the right way up (sync_levels.h)
    float depth_ref;   // the sync depth of better times (MHz; 0: none yet)
    float sign = 1;    // the polarity: -1 for a signal that is upside down in the stream (sync at the high end)
  };
  // After every block (`seconds` of signal): in or out, by how noisy the decoder finds the sync, and how wide and
  // where, by the levels it has. In whole MHz and quarters of one, so that it is not retuned for nothing.
  void steer(const Sync &s, double seconds);

  // ---- demod()'s side ----
  // The filter as steer() last wanted it. True: it has changed (the caller tunes its mixer again: centre()).
  bool retune();
  // The filter's middle, MHz above the carrier (0 with the filter out). The mixer brings it to 0, a low-pass does
  // the rest, and the discriminator's output gets it added back, so that the decoder's levels are where they were.
  float centre() const { return _centre; }
  struct Stream {
    const float *r, *q;
  };
  // A chunk of the stream, n samples of I at r[kHistory] on and of Q at q[kHistory] on (the kHistory entries in
  // front are this one's to fill: the stream's last samples before the chunk). What the discriminator reads, n
  // samples each: the chunk through the filter, or with the filter out half its length early: delayed by as much
  // as the filter delays, without a sample being moved.
  Stream run(float *r, float *q, int n);
  // Where the stream's own 0 Hz is: shift_hz under the carrier's place (FrontEnd::set_shift); fs_in: the stream's
  // rate before any halfband. The adapter's DC there and the band's edges are left out of what look() reads.
  void set_stream(double shift_hz, double fs_in);
  // A chunk of the mixed samples as run() is about to get them (n of I at r, of Q at q, after the room in front):
  // every kSpecEvery-th stretch of kSpecN of them into the power spectrum, and every kSpecWindows stretches what it
  // shows (span). Cheap: an FFT of 128 points every 8192 samples (4 % of demod()'s time on a PC).
  void look(const float *r, const float *q, int n);

  // ---- any thread ----
  // Where the carrier goes, MHz of discriminator output (the stream's frame: an upside-down signal has its sync tip
  // at hi), as the spectrum of the last tenth of a second or so shows it: the lowest and the highest place the carrier
  // rests at (the top of the hump at either end of where its power stands out of the noise). lo > hi: no carrier
  // stands out.
  struct Span {
    float lo = 1, hi = 0;
    bool found() const { return lo <= hi; }
  };
  Span span() const { return _span.load(std::memory_order_relaxed); }
  float width() const { return _want.load(std::memory_order_relaxed).width; }  // as wanted, MHz (0: out)
  // The filter retune() last took: what the samples that demod()'s side is giving out now went through. (A reader
  // on another thread may still have samples from before it in hand: as many as wait between the two.)
  Shape in_use() const { return _used.load(std::memory_order_relaxed); }
  uint64_t changes() const { return _changes.load(std::memory_order_relaxed); }  // times it came in, went out or was retuned

private:
  static constexpr float kOn = 24, kOff = 36, kDepths = 6, kMinMhz = 7, kMaxMhz = 13;
  static constexpr float kMinDepth = 1.0f;  // MHz: a sync depth below any transmitter's (they are 1.3 to 2.0)
  static constexpr double kJudgeS = 0.1;    // in is judged over about this long,
  static constexpr double kLeaveS = 1.0;    // out again over about this long;
  static constexpr double kLostS = 1.0;     // out when the lock has been gone for this long;
  static constexpr double kSmoothS = 0.3;   // and the filter's middle follows the levels over this long
  static constexpr float kTipRoomMhz = 1.25f;  // the filter's edge so far beyond the tip as the spectrum has it
  // the filter's middle to the tip, in sync depths (as the levels place it), and the deepest sync a transmitter has
  // (the deepest measured: 2.3 MHz)
  static constexpr float kTipDepths = 1.75f, kDeepestMhz = 2.6f;
  // The spectrum (look): stretches of kSpecN samples (Hann), one every kSpecEvery, kSpecWindows of them summed (at
  // 20 MS/s a tenth of a second: steady to a bin from one to the next on the weakest signals measured). Where the
  // carrier goes: from its strongest bin outwards, the last bin over kSpecOver times the noise on that side (a low
  // share of its bins, kSpecNoise; each bin a median of five, so that a spur one or two bins wide is no carrier) or,
  // on a strong signal, over kSpecRel of the strongest bin's (its edges and the window spread it further), across
  // gaps of kSpecGapMhz. (The tip's hump stands 3 to 6 dB over the noise on signals 2 to 7 dB over it in 20 MHz;
  // between it and blanking the carrier passes quickly, and the adapter's DC lies there too, 2 MHz under the
  // carrier: a gap of a MHz and more.) Then the strongest bin within kSpecPeakMhz back in from that last one: the
  // top of the hump, where the carrier rests. (By the last bin alone the tip came out further than it is, the more so
  // the stronger the signal: a filter 2 MHz wider than needed on signals 8 dB over the noise, 10 % more of it in the
  // picture.) Whether an end stopped short of the adapter's DC goes with it (_short_of_dc: a tip there is left out;
  // steer() judges whether one could be). No bin kSpecFound times over the noise of the whole band: no carrier.
  static constexpr int kSpecN = 128, kSpecEvery = 8192, kSpecWindows = 256;
  static constexpr double kSpecOver = 0.5, kSpecFound = 1.0, kSpecRel = 0.03, kSpecNoise = 0.2, kSpecGapMhz = 2.0,
                          kSpecPeakMhz = 0.75;

  void fir(const float *s, int n, std::vector<float> &out) const;
  void read_span();  // what the spectrum summed so far shows, into _span; then it starts again

  double _fs;
  bool _always_in;
  // What steer() wants and retune() takes, and what retune() took: each one value, stored and read whole.
  std::atomic<Shape> _want{}, _used{};
  std::atomic<uint64_t> _changes{0};
  // steer(): is the sync noisy (noisy: the filter is in); how long the lock has been gone; where the levels put
  // the filter's middle and the sync depth, both smoothed (_at_n: times measured); and the deepest sync depth seen
  NoisyLatch _noise{kOn, kOff};
  double _lost = 0;
  float _at = 0, _now = 0, _depth = 0, _tip_reach = 0;  // (_tip_reach: from the middle to the tip by the spectrum)
  int _at_n = 0;
  // retune(), run(): the filter in use, its taps, the stream's last kHistory samples (I and Q), and a chunk
  // through the filter
  float _width = 0, _centre = 0;
  float _h[kTaps] = {};
  std::vector<float> _hist_r, _hist_q;
  std::vector<float> _fr, _fq;
  // look(): the stream's own 0 Hz under the carrier and its rate (set_stream), the stretch being filled and how
  // much of it is, samples to the next stretch, the spectrum so far (in the mixer's frame: started again when the
  // filter's middle moves) and of how many stretches; read_span()'s bins; and what it last made of them
  double _shift_mhz = 0, _fs_in = 0;
  std::unique_ptr<Fft> _fft;
  std::vector<float> _win;
  std::vector<std::complex<float>> _buf, _bins;
  int _fill = 0, _skip = 0, _windows = 0;
  std::vector<double> _pow;
  std::vector<float> _f, _p, _e, _sorted;
  std::atomic<Span> _span{};
  std::atomic<int> _short_of_dc{0};  // read_span: the carrier ended short of the DC (bit 0: at lo, bit 1: at hi)
};

}  // namespace kp
