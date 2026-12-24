// fpvDROID front end: a weak signal's carrier followed ahead of the discriminator (PictureOpts::follow_carrier, the
// app's "Weak signal recovery"; behind the channel filter, while that is in: FrontEnd::demod).
//
// An FM discriminator works while the carrier is some 10 dB over the noise in the band it is given. Under that the
// noise turns the carrier's phase right round now and then (a click: a black or white speck), and its output is
// pulled towards the middle of the band. The channel filter (channel_filter.h) has to let the signal's whole swing
// through, sync tip to white, and the colour either side: 10 MHz. But at any one moment the signal needs far less
// than that, and a line of video is much like the lines before it. So:
//  - Where the carrier is, by the line in hand and the lines before it, which has no such threshold: carrier_lines.h.
//  - The signal is turned back by that frequency (turn_back). What is left is what the line has and the lines before
//    had not, and the colour, whose phase turns round from line to line. It goes through a filter that can now be
//    narrower, and is the narrower the weaker the signal (_bank): under 8 dB or so the detail between 1.2 and 2.8 MHz
//    goes, which is mostly noise by then, and under 5 the colour goes down.
//  - The discriminator takes that, and the frequency is added back onto its output.
//
// MEASURED on ten clips of known scenes behind recorded weak links, on top of the combining and the line hold as they
// are (likeness to the scene: SSIM x 100): 67.2 -> 72.8 and 59.0 -> 65.4; lines that find their hsync 81 -> 95 in a
// hundred. Under 6 dB carrier over noise it brings detail back (what the picture tells of the scene between 0.1 and
// 4.2 MHz goes to two to six times as much under 2 dB). From there to 8 or 9 dB it takes speckle out and some real
// detail with it: letters of the OSD keep 67 of 100 of their contrast at a steady 8 dB, 88 without. (With the filter
// open to 11 dB sooner they keep 84, and the picture is grainier for it all the way: tried, and not liked.)
//
// What is left of the noise is alike over the length of a burst: in a burst's mean it is 0.23 of the colour path's at
// 12 dB and 0.36 at 5 and under, for the 0.2 of a stream nobody follows, which is what the colour's reference counts
// with (colour_reference.h: kNoise). It trusts a burst that much too much then; no harm of it was found.
//
// How strong the carrier is over the noise is read off the stream as well (carrier_strength.h). Without one the stream
// goes on as it came, only as late.
//
// Written once, for either arithmetic (lanes.h). What it turns the signal by it counts in whole numbers, a turn being
// all there is of them: they add up without a wrap to look for, and what goes back onto the output is what was taken off,
// to the bit.
#pragma once
#include <cstdint>
#include <vector>

#include "carrier_lines.h"
#include "carrier_strength.h"
#include "discriminator.h"
#include "even_fir.h"
#include "history.h"

namespace kp {

constexpr int kTrackDelay = CarrierLines::kAhead + kFirHistory / 2;  // so many samples late is what comes out
constexpr int kTrackReach = 2 * CarrierLines::kAhead + kFirHistory;  // a sample tells on so many after it (and, less,
                                                                     // the lines after)

template <class N> class CarrierTrack {
public:
  using T = typename N::T;
  static constexpr int kMost = CarrierStrength::kMost;  // a chunk, at most
  static constexpr int kKept = 64;                      // samples there are to be in front of a chunk
  static constexpr int kOver = CarrierLines::kOver;     // ... and behind it, whatever they are
  static_assert(kKept >= CarrierLines::kBefore && kKept >= kTrackDelay + N::kN && kOver >= kDiscriminatorOver);

  // fs: the stream's sample rate where it sits, ahead of the discriminator.
  explicit CarrierTrack(double fs);

  // A chunk of the stream through the discriminator with its carrier followed, n samples as the channel filter left
  // them (y), with the kKept before them in front, and as they were before it (x; as late as y). period: the decoder's
  // line period, samples. taps: the channel filter's. out[i], for i < n: the discriminator's output at sample
  // i - kTrackDelay, MHz, and `centre`. (Whoever does not want it followed gives the discriminator the stream as late
  // itself, so that the picture does not step sideways when it comes in.)
  void demod(IqAt<T> y, IqAt<T> x, int n, double period, const float taps[kFirTaps], float centre, float *out);
  // A chunk was not followed: the next to be starts anew.
  void stop() { _following = false; }
  // n samples were lost on the way just before the chunk that comes next (CarrierLines::lost).
  void lost(uint64_t n, double period) {
    if (_following) _lines.lost(n, period);
  }
  // The mixer moved (CarrierLines::moved).
  void moved(double by) { _lines.moved(by); }
  // Of each of the last chunk's outputs: is it noise more than signal (1) or not (0)?
  const uint8_t *noisy() const { return _strength.noisy(); }

private:
  // The narrower filter, one for each dB from kFromDb on: a low-pass of 0.7 MHz at 0 dB and 1.2 at 6; open to
  // 2.8 MHz from kOpenDb to kOpenAllDb; and the colour (4.5 to 7 MHz) down to kLeastColour of its size, from
  // kColourDb[1] to [0].
  static constexpr int kFromDb = -6, kFilters = 24;
  static constexpr float kOpenDb = 8, kOpenAllDb = 14, kLeastColour = 0.2f, kColourDb[2] = {1, 5};

  void begin(IqAt<T> y);
  void turn_back(IqAt<T> y, int n, const typename N::Whole *steps, T *zr, T *zq);

  double _fs;
  bool _following = false;
  CarrierStrength _strength;
  CarrierLines _lines;
  typename N::Whole _phase = 0;                  // what the last sample was turned back by
  WithHistory<T, kKept> _zr, _zq;                // the stream turned back
  WithHistory<typename N::Whole, kKept> _steps;  // ... and by how much more each sample was than the one before it
  std::vector<std::vector<float>> _bank;         // the narrower filters, and the one in use
  EvenFir<N> _narrow;
  std::vector<T> _fr, _fq;  // what goes to the discriminator, with N::kN samples in front
};

extern template class CarrierTrack<Lanes32>;
#if defined(__aarch64__)
extern template class CarrierTrack<Lanes16>;
#endif

}  // namespace kp
