// fpvDROID front end: a weak signal's carrier followed ahead of the discriminator (PictureOpts::follow_carrier, the
// app's "Weak signal recovery"; behind the channel filter, while that is in: FrontEnd::demod).
//
// An FM discriminator works while the carrier is some 10 dB over the noise in the band it is given. Under that the
// noise turns the carrier's phase right round now and then (a click: a black or white speck), and its output is
// pulled towards the middle of the band. The channel filter (channel_filter.h) has to let the signal's whole swing
// through, sync tip to white, and the colour either side: 10 MHz. But at any one moment the signal needs far less
// than that, and a line of video is much like the lines before it. So:
//  - Where the carrier is (follow): each sample times the conjugate of the one 0.1 us before it, whose angle is the
//    frequency, added up over 0.8 us and, by kLines, over the lines before (each line back counts kLines times as
//    much as the one after it). Added up before the angle is taken there is no threshold: the noise averages out,
//    whatever its size, but for a constant, which is known and taken off.
//  - The signal is turned back by that frequency (turn_back). What is left is what the line has and the lines before
//    had not, and the colour, whose phase turns round from line to line. It goes through a filter that can now be
//    narrower, and is the narrower the weaker the signal (_bank): under 8 dB or so the detail between 1.2 and 2.8 MHz
//    goes, which is mostly noise by then, and under 5 the colour goes down.
//  - The discriminator takes that, and the frequency is added back onto its output (Stream::add).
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
// How strong the carrier is over the noise is read off the stream too: what the channel filter took off it is noise
// (measure). Said for every kBlock samples, it is also how a dropout or a burst of interference is known (noisy()): the
// discriminator's output, tame now, no longer shows it (torn_lines.h).
#pragma once
#include <cstdint>
#include <vector>

#include "even_fir.h"

namespace kp {

class CarrierTrack {
public:
  static constexpr int kTaps = EvenFir::kTaps;  // the narrower filter's
  static constexpr int kSpan = 4;   // the products are added up over 2 kSpan + 1 of them, 0.1 us apart
  static constexpr int kGrid = 4;   // the frequency is worked out for every fourth sample
  static constexpr int kAhead = 2 * kSpan + kGrid;  // so many samples after a sample say where the carrier is there
  static constexpr int kDelay = kAhead + kTaps / 2;      // so late is what comes out
  static constexpr int kReach =
      2 * kAhead + kTaps - 1;  // a sample tells on so many after it (and, less, the lines after)
  static constexpr int kMost = 4096;                     // a chunk, at most
  static constexpr int kKept = 64;                       // samples kept in front of a chunk

  // fs: the stream's sample rate where it sits, ahead of the discriminator. half: its filter counts in 16-bit floats
  // (half.h; only on a core that has them, DecoderOpts::half_floats)
  explicit CarrierTrack(double fs, bool half = false);

  struct Stream {
    const float *r, *q;  // what the discriminator reads: n samples, and the one before them at [-1]
    const float *add;    // ... and what is added to its output, MHz (null: nothing)
  };
  // A chunk of the stream as the channel filter left it (yr, yq) and as it was before it (xr, xq; as late as y), n
  // samples of each. period: the decoder's line period, samples (over 0: without a lock, pass()). taps: the channel
  // filter's, ntaps of them.
  Stream follow(const float *yr, const float *yq, const float *xr, const float *xq, int n, double period,
                const float *taps, int ntaps);
  // The same with nothing to be followed (the channel filter out, no lock, the switch off): the stream as it came, as
  // late as follow() has it, so that the picture does not step sideways when it comes in.
  Stream pass(const float *yr, const float *yq, int n);
  // ... for a caller that keeps its stream late itself (in 16-bit floats): of a chunk of n samples the last m, which
  // are kKept or all there are.
  void passed(const float *yr, const float *yq, int m, int n);
  // n samples were lost on the way just before the chunk that comes next: the lines before it lie so much further back.
  // (Not told of it, the first lines after a hole have the carrier followed where those had it elsewhere in the line:
  // MEASURED on a signal 5 dB over the noise: 0.90 MHz off in the first line, where the others are 0.61.)
  void lost(uint64_t n, double period);
  // Whether the last chunk was follow()'s.
  bool following() const { return _following; }
  // Of each sample follow() last gave out: is it noise more than signal (1) or not (0)?
  const uint8_t *noisy() const { return _noisy.data(); }

private:
  static constexpr int kBlock = 64;    // how strong the signal is is said for so many samples at a time
  static constexpr int kRing = 2048;   // of the grid's points: more than a line of them, and than a chunk
  static constexpr int kPiece = 256;   // ... worked out so many at a time
  // The lines before: each counts this much of the one after it.
  static constexpr float kLines = 0.8f;
  // The narrower filter, one for each dB from kFromDb on: a low-pass of 0.7 MHz at 0 dB and 1.2 at 6; open to
  // 2.8 MHz from kOpenDb to kOpenAllDb; and the colour (4.5 to 7 MHz) down to kLeastColour of its size, from
  // kColourDb[1] to [0].
  static constexpr int kFromDb = -6, kFilters = 24;
  static constexpr float kOpenDb = 8, kOpenAllDb = 14, kLeastColour = 0.2f, kColourDb[2] = {1, 5};
  // A block is noise more than signal where the signal is under this much of the noise in 10 MHz (2 dB).
  static constexpr float kNoisy = 1.585f;
  // Without a carrier the sums over the lines make a picture of the noise, with pulses at any place, and the
  // decoder's grid and levels follow those. So under kNoneDb, as it was over the last few ms (kNoneS, a carrier
  // counted as no more than its noise, so that it is soon seen to be gone), the stream goes on as it came; and so it
  // does at first, until a carrier is seen. MEASURED: judged over 10 ms from any strength, 26 of 480 signals that
  // were gone for 8 to 50 ms were drawn wrong for up to a second after, and 33 of 180 gone for 0.1 to 0.6 s; so, 1
  // and 1.
  static constexpr double kNoneDb = -4, kNoneS = 0.004;
  // Where the line in hand holds one frequency for kAnewPoints points of the grid or so (3 us), and another than the
  // lines before did (the broad pulses of the vertical sync, the picture's first line, the edge of something large),
  // those count for nothing: from there on the sums begin anew. From kAnew[0] to [1] of the carrier's own part of
  // such a sum, by how much what it adds up to along the lines before is short of what it is. (Not where the signal
  // is far under its noise, kSureDb: it would be the noise that says so. From 1 to -3 dB, as that was at first, no
  // vertical sync came through at -2 and under, and a signal acquired there had no picture, with 95 % of its lines.)
  static constexpr int kAnewPoints = 15;
  static constexpr float kAnew[2] = {0.15f, 0.35f}, kSureDb[2] = {-5, -3};

  void begin();
  void take(const float *yr, const float *yq, int n);
  void measure(const float *yr, const float *yq, const float *xr, const float *xq, int n, const float *taps, int ntaps);
  void points(int n, double period);
  void lines_before(int count, double period, float *sr, float *sq);
  void put(int count, const float *sr, const float *sq);
  void turn_back(int n);

  double _fs;
  int64_t _at = 0;      // samples taken before the chunk in hand
  bool _following = false;
  std::vector<float> _yr, _yq;  // the stream, kKept in front; the last chunk's _in are still where they were put
  int _in = 0;
  std::vector<float> _zr, _zq;  // ... turned back
  std::vector<float> _fr, _fq;  // ... and through the narrower filter: what goes out, one in front
  std::vector<float> _freq;     // the frequency each sample was turned back by (turns a sample), as late as _z ...
  std::vector<float> _add;      // ... and as late as the output, MHz
  std::vector<std::vector<float>> _bank;  // the narrower filters, and the one in use
  EvenFir _narrow;
  // the grid's points: the next one to work out (sample kGrid times that), and how many running there have been; their
  // sums (each twice, kRing apart, so that a stretch of them is in one piece) and their frequencies
  int64_t _next = 0, _points = 0;
  std::vector<float> _sr, _sq, _f;
  uint32_t _phase = 0;    // what the last sample was turned back by (2^32 a turn)
  // how strong the carrier is
  float _db = 0;          // the carrier over the noise in 10 MHz, this chunk
  double _carrier = 0;    // ... as a power, over kNoneS
  bool _none = false;     // ... too little for there to be one
  float _own = 0;         // the carrier's own part of a point's sum ...
  float _of_noise = 0;    // ... and the noise's (the channel filter makes neighbours alike)
  float _blk_in = 0, _blk_out = 0;  // the last block's power through the channel filter, and what that took
  std::vector<uint8_t> _late, _noisy;
  float _along = 0, _by_itself[2] = {};  // the last few points: along the lines before, and by themselves
};

}  // namespace kp
