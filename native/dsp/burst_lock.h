// fpvDROID decoder: what the bursts say of a line's colour: whether there is any to decode, the phase of the
// transmitter's subcarrier it is drawn against (measured, as the bursts are, against a free-running oscillator: Burst),
// and how noisy it is, by which it is drawn calm (Calm, LineNoise).
//
// NTSC: by a reference that takes each burst for what its noise leaves it worth (colour_reference.h), whatever the
// signal's strength. Its colour gets paler the less sure that is, and there is none where there is no burst.
//
// PAL: by a PLL that follows the bursts line by line, and its small frequency error with it; and a colour killer that
// says whether there is colour. The burst's +-45 degree swing gives each line's V switch. A signal whose sync is
// noisy has no colour: its bursts are mostly noise. (The other way wants the lines' V switch from more than one
// line.) The drift is kept within kDriftMost: 0.3 rad a line, 750 Hz, well inside what the PLL pulls back from (about
// 1.5; from 2 or so it slips cycles for ever) and far over what two crystals give (some tens of ppm each). That is
// all that bounds it where bursts are followed through noise.
//
// The PLL follows two lines' bursts at a time. Which of its two bursts a line has is read from the side
// of the reference the burst lies on, which is right within 45 degrees of the subcarrier. Followed line by line by
// that reading, the burst's error taken 45 degrees back from where it lies, a reference within 45 degrees of half a
// turn off is held there: each line is taken for the other kind, its burst found 90 degrees off, one way and the
// other by turns, and the steps cancel. The errors are too large for the colour killer and every V switch is read
// wrong. That is one phase in four, and the reference is anywhere against the subcarrier when a signal comes up at
// full strength whose bursts were not there to follow: a camera or a transmitter switched on (a battery changed),
// another one on the channel. (A re-acquisition of the same standard keeps the reference.) 7 of 32 such restarts of
// the test signal stayed grey; noise shakes the loop out of it, so a signal 20 dB over the noise was grey for a third
// of a second on average, one at 30 dB and over for as long as it lasted.
// But a line's burst and the one before it lie either side of the subcarrier, whatever the reference: their sum is
// on the subcarrier, so following it leaves a reference half a turn off at once, and only a reference that is right
// is held. The V switch is still read line by line. Each burst is in two such sums, so the reference follows them by
// kPairStep, half of a line's own kEachStep (a fifth): by a fifth the reference's noise rose a quarter over line by
// line's (0.23 rad rms against 0.19 with 0.4 rad of noise on each burst); by a tenth it is a little less (0.17), and
// the colour lasts further into the noise (with 0.6 rad, grey for 48 % of the lines where line by line was for 59 %).
// Colour is back within 10 lines of a jump of the subcarrier.
// A line whose last burst was not the line before's (none measured, or the start) is followed by itself as before.
#pragma once
#include <algorithm>
#include <complex>
#include <cstdint>

#include "colour_reference.h"
#include "sync_noise.h"

namespace kp {

// A line's burst, as whatever made the line's colour measured it (the notch chain: PictureFilters::burst; the
// whole-line separator: LineSeparator::take): its mean against a free-running oscillator at the nominal
// subcarrier, the same one for every line, MHz, at its size in the signal (the colour killer weighs it against the
// sync depth); and the colour path's noise over it, a sample (mean square: how far the burst's samples lie from
// their mean), on the same scale.
struct Burst {
  std::complex<float> mean;
  float noise;
};

// How calm a noisy signal's colour is drawn (NTSC). By the notch chain (LineDrawer::draw_colour_calm): U and V smoothed
// down the field and along the line, by this much. By the whole-line separator, which goes by LineNoise::power for how
// much: over the cells of colour_cells.h (any share over 0).
struct Calm {
  float share = 0;  // down the field: the line's own share of what is drawn, the rest being what the lines above
                    // it had (0: not calm, the colour as it comes)
  int cells = 0;    // along the line: the mean over so many cells either side (a cell: a few pixels)
};

// How noisy a line's colour path is, and how far that is filtered away (PictureOpts::noise_filter, noise_filter.h).
struct LineNoise {
  float filter = 0;  // 0: not at all (the line is drawn as it comes), 1: whole
  float power = 0;   // a sample, mean square, MHz^2 (as Burst::noise, over the last lines; 0: not known)
};

// What the burst lock makes of a line: whether it is in colour, and the reference its colour is drawn against. Both
// ways of drawing a line take it (LineDrawer::draw, LineSeparator::refer).
struct LineColour {
  bool on = false;          // the line is drawn in colour
  bool v_switched = false;  // PAL: its V is switched
  double phase = 0;         // the reference phase after its burst, rad ...
  float size = 0;           // ... and the burst amplitude its colour is drawn against, MHz
  Calm calm;                // how calm that is drawn (share 0: as it comes)
  LineNoise noise;          // how noisy, and how far that is filtered away (filter 0: not at all)
};

class BurstLock {
public:
  // A new standard: all of it starts over (no colour until its bursts say so, no reference yet, nor its drift:
  // another subcarrier), but for how noisy the sync is, which is the signal's whatever its standard.
  void set_std(bool pal) {
    const NoisyLatch noise = _noise;
    *this = BurstLock();
    _noise = noise;
    _pal = pal;
  }
  // How noisy the sync is now (SyncNoise::snr, as often as it has a new one). A signal whose sync is noisier than
  // kSnrOff has no colour in PAL (its bursts' phase is mostly the noise's), and in NTSC its colour is a noisy one's
  // (calm). Judged over a tenth of a second or so, as the front end's channel filter is.
  void sync_snr(float snr) {
    _noise.update(snr, 0.02f);
    _snr = _snr > 0 ? _snr + 0.1f * (snr - _snr) : snr;
  }
  // The signal has jumped, or has been acquired again: its subcarrier may be anywhere now. (PAL's is found within ten
  // lines as it is.)
  void moved() { _ref.moved(); }
  // A line whose hsync was not found has colour too, if the decoder has its start.
  bool every_line() const { return !_pal; }
  // The burst of line `line`: the reference follows it. depth: the sync depth, which a burst's size is judged by.
  // pal_v: the line's V switch (PAL). Is the line in colour?
  bool line(const Burst &b, int64_t line, float depth, bool &pal_v);

  bool on() const { return _on; }                    // colour is being decoded
  double phase() const { return _phase; }            // the reference phase after the last burst (rad) ...
  float size() const { return _size; }               // ... and the burst amplitude the colour is drawn against
  Calm calm() const;                                 // ... and how calm it is drawn
  LineNoise noise() const;                           // ... and how noisy it is
  float err() const { return _err; }                 // the bursts' mean |phase| against it (rad)

private:
  static constexpr float kSnrOff = 12, kSnrOn = 16;
  static constexpr int kLines = 128, kMin = 32;
  // PAL: the reference follows each burst by kEachStep of its error, and its drift by kEachDrift of it; two lines'
  // bursts together (see the top) by half of each.
  static constexpr double kEachStep = 0.2, kEachDrift = 0.01;
  static constexpr double kPairStep = kEachStep / 2, kPairDrift = kEachDrift / 2;
  static constexpr double kDriftMost = 0.3;  // rad a line: 750 Hz off the nominal subcarrier (see the top)
  // The sync is not the colour. Behind the front end's channel filter the sync's snr rises (by a third to a half on the
  // G7's recordings) and the colour path's noise much less: a signal 8 dB over the noise had a sync snr of 16 with its
  // bursts no stronger than the noise over them. So the colour is a noisy signal's as well with the bursts' power under
  // kBurstOff times the colour path's noise, over the last kLines lines, and until it is kBurstOn times that again. (A
  // fair signal at a sync snr of 30 has 11; clean ones 40 to 180. The snowy ones, 0.7 to 1.5.)
  static constexpr float kBurstOn = 3, kBurstOff = 2;
  // The bursts' power and the colour path's noise over them, each the mean of the last kLines lines (of `lines` so
  // far), and whether that is clean (see above).
  struct BurstsOverNoise {
    float power = 0, noise = 0;
    int lines = 0;
    bool clean = true;
    void add(std::complex<float> b, float line_noise) {
      lines = std::min(lines + 1, kLines);
      const float a = 1.f / static_cast<float>(lines);
      power += a * (std::norm(b) - power);
      noise += a * (line_noise - noise);
      if (lines >= kMin) clean = power >= (clean ? kBurstOff : kBurstOn) * noise;
    }
  };
  static constexpr Calm kNoisyCalm{0.1f, 3};  // a noisy signal's colour is drawn this calm
  // A moderately noisy signal's is drawn calm too, the more the noisier the sync: not at all at a sync snr of kEachHi
  // and over, at the most (kEachCalm) at kEachLo and under. Measured on a still scene against the mean of 200 of its
  // pictures (its true colours): one recording at sync snr 27 had its colour error go from 13.1 to 5.2 at that
  // strength (stronger smoothing gained little more and blurred more), a clean one with noise added from 13.7 to 5.3
  // at snr 29 and from 8.2 to 3.8 at 44, while the blur at colour edges doubles (2.9 to 5.7) at any snr. A clean
  // signal (snr 57 there) keeps its sharp colour.
  static constexpr Calm kEachCalm{0.3f, 2};
  static constexpr float kEachHi = 50, kEachLo = 30;
  // The noise filter goes by the colour's own noise, which the sync does not show: an FM signal's noise grows with the
  // frequency, and the colour sits at the top of the band. A signal whose sync reads 110 to 140 (the quad 90 m off on
  // 10 mW; kEachHi is 50) has a sky mottled purple and green by it, 2.5 to 4 levels of 255 from picture to picture,
  // where the same sky has 1 with the quad close by. Not at all with the noise under kNoiseLo of the bursts' size (the
  // close signal reads 0.053, 0.047 to 0.067 as it goes), whole from kNoiseHi (0.075 at a sync snr of 140).
  static constexpr float kNoiseLo = 0.055f, kNoiseHi = 0.067f;

  // The reference's drift follows a phase error of e rad, found on line `line` (before note() has it): by e over
  // the lines since the last burst, and kept within kDriftMost (see the top).
  void drift(double e, int64_t line) {
    const double lines = static_cast<double>(std::max<int64_t>(1, line - _last_line));
    _dphi = std::clamp(_dphi + e / lines, -kDriftMost, kDriftMost);
  }
  bool follow_pal(const Burst &b, int64_t line, float depth, bool &pal_v);
  void note(int64_t line, std::complex<float> d, float mag, float e);
  bool killer(bool ok);

  bool _pal = false;
  NoisyLatch _noise{kSnrOff, kSnrOn};  // the sync is too noisy for a line's burst
  ColourReference _ref;                // NTSC
  double _phase = 0;             // the reference phase after the last burst (rad)
  float _size = 0, _err = 1;     // size(), err()
  bool _on = false;
  float _snr = 0;                // the sync's snr lately (0: not known)
  // PAL's PLL: its drift, rad a line; the line of the last burst (-1: none yet) and that burst, against the reference
  // predicted for its line; the bursts' amplitude, MHz, smoothed; and the colour killer's count, up with a good burst
  // and down two with a bad one
  double _dphi = 0;
  int64_t _last_line = -1;
  std::complex<float> _last_d{};
  float _mag = 0;
  int _good = 0;
  BurstsOverNoise _bursts;
};

}  // namespace kp
