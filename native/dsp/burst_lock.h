// fpvDROID decoder: the colour reference. A per-line PLL on the burst tracks the transmitter's subcarrier phase
// (and its small frequency error) against the free-running oscillator the bursts are measured with (Burst), and a
// colour killer says whether there is colour to decode. PAL: the burst's +-45 degree swing gives each line's V
// switch.
//
// fpvDROID: colour from a noisy signal (Way::mean). One line's burst is then mostly noise (an FM signal's noise
// grows with the frequency, and the burst sits at the top of the band): a reference that follows each burst a
// fifth of the way swings with the noise, and the picture gets bands of green and purple. But the subcarrier is as
// steady as the line period, and the hold has every line's start whether its hsync was found or not (line_hold.h):
// so the bursts of the last kLines lines, each turned back by the reference predicted for its line, are averaged,
// and the reference follows that mean slowly. How much of the bursts' size is left in the mean (1 without noise,
// about 0.1 with nothing but noise) says whether there is colour to be had: under kOff there is none. Above it the
// picture's colour is drawn smoothed along the line and down the field (Calm), and its saturation is turned down
// by the share of signal in what the colour path then gives: the burst's size, squared, against that and what is
// left of the path's noise (kNoise of a sample's). The picture's colours stay where they are, paler, and the
// coloured snow is as much paler.
// NTSC only so far: PAL's swinging burst wants the lines' V switch from more than one line as well. PAL keeps the
// cut (Way::cut): no colour while the sync is noisy.
//
// The sync is not the colour, though. Behind the front end's channel filter the sync's snr rises (by a third to a
// half on the G7's recordings) and the colour path's noise much less: a signal 8 dB over the noise came out of the
// averaging at a sync snr of 16 with its bursts no stronger than the noise over them, and up to a fifth of its
// pixels turned into coloured snow. So line by line also wants the bursts themselves clean (NTSC): their power over
// the colour path's noise, over the last kLines lines, at least kBurstOff; once under it, kBurstOn to be clean again.
// (Until kMin lines are in, the sync alone says.) Where line by line is right it is 10 and more: a fair signal at a
// sync snr of 30, 11; clean ones 40 to 180. The snowy ones, 0.7 to 1.5.
//
// The reference's drift (rad a line: how far the subcarrier is off the oscillator, which is the VTX camera's crystal
// and the adapter's; 0.02, 50 Hz, on an LG G7's field capture) follows the bursts as its phase does. Averaged, it
// follows the mean while that holds the bursts (over kOff), and not through a fade: a mean of noise has a phase at
// random, and following it made a random walk of the drift (0.02 to 1.18 rad a line in 8 s of a weak field
// capture's hold). Line by line pulls a drift back from about 1.5 rad a line off; from 2 or so it slips cycles for
// ever, so a G7 that held its grid for half a minute through a signal at the noise stayed grey for 70 s at full
// strength (2026-12-20), until a retune. Kept through a fade, the drift is still the signal's after it: bursts as
// large as their noise, back after 6000 lines at the noise, are in colour again 130 lines on (the slowest of 32
// runs of noise: 166), where a drift that followed the noise took 500 (3900).
// But only through a fade: a mean that has been without the bursts for kFade lines is followed again. The mean is
// of kLines lines and pulls back next to no error of the drift, so where noise pushes the drift off while the mean
// still holds the bursts, it loses them, and a drift kept from then on never has them back. Of 32 runs of such a
// noisy signal 3 never came into colour that way, and over a minute the 32 were in colour for 90 % of the lines,
// against all of them with the drift followed throughout. Followed again after kFade lines, 99.8 %; and what
// keeping it gains on the field recordings (1 to 3 lines in colour in a 100) is the same from 8192 lines up, where
// with 4096 one recording lost 3 in a 100.
// As a guard the drift is kept within kDriftMost too: 0.3 rad a line (750 Hz: 210 ppm of NTSC's subcarrier, 170 of
// PAL's), well inside what line by line pulls back from and far over what two crystals give (some tens of ppm
// each). That is all that bounds it where bursts are followed line by line through noise (PAL, or without the
// hold).
//
// PAL: the reference follows two lines' bursts at a time. Which of its two bursts a line has is read from the side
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
#include <cmath>
#include <complex>
#include <cstdint>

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

// How calm a noisy signal's colour is drawn (LineSeparator::draw, LineDrawer::draw_colour_calm): U and V smoothed
// down the field and along the line.
struct Calm {
  float share = 0;  // down the field: the line's own share of what is drawn, the rest being what the lines above
                    // it had (0: not calm, the colour as it comes)
  int cells = 0;    // along the line: the mean over so many cells either side (a cell: a few pixels)
};

// How quiet a line is drawn (PictureOpts::quiet): the noise smoothed away where the picture is level, out of its
// colour (LineSeparator::quiet_colour) and its brightness (quiet_brightness).
struct Quiet {
  float along = 0;  // how far (0: not at all, 1: whole). Of the colour, along the line: how much of each pixel's is the
                    // mean of its level neighbours'
  float share = 1;  // of the colour, down the field: the line's own share of what is drawn where the row above is as
                    // bright, the rest being what that row had
  float noise = 0;  // the colour path's noise, a sample (rms, MHz: as Burst has it): what differs by more than noise
                    // makes it is the picture's
};

// What the burst lock makes of a line: whether it is in colour, and the reference its colour is drawn against. Both
// ways of drawing a line take it (LineDrawer::draw, LineSeparator::refer).
struct LineColour {
  bool on = false;          // the line is drawn in colour
  bool v_switched = false;  // PAL: its V is switched
  double phase = 0;         // the reference phase after its burst, rad ...
  float size = 0;           // ... and the burst amplitude its colour is drawn against, MHz
  Calm calm;                // how calm that is drawn (share 0: as it comes)
  Quiet quiet;              // how quiet (along 0: as it comes)
};

class BurstLock {
public:
  // can_average: the decoder has every line's start, found or not (DecoderOpts::hold), so that a noisy signal's
  // bursts can be averaged
  explicit BurstLock(bool can_average) : _can_average(can_average) {}
  // A new standard: all of it starts over (no colour until its bursts say so, no reference yet, nor its drift:
  // another subcarrier), but for how noisy the sync is, which is the signal's whatever its standard.
  void set_std(bool pal) {
    const NoisyLatch noise = _noise;
    *this = BurstLock(_can_average);
    _noise = noise;
    _pal = pal;
  }
  // How noisy the sync is now (SyncNoise::snr, as often as it has a new one). The burst of a signal whose sync is
  // noisier than kSnrOff is not one to take colour from line by line: its phase is mostly the noise's. Judged over
  // a tenth of a second or so, as the front end's channel filter is.
  void sync_snr(float snr) {
    _noise.update(snr, 0.02f);
    _snr = _snr > 0 ? _snr + 0.1f * (snr - _snr) : snr;
  }
  // The sync is that noisy, and the bursts are averaged: then a line whose hsync was not found has colour too, if
  // the decoder has its start.
  bool averaging() const { return way() == Way::mean; }
  // The burst of line `line`: the reference follows it. depth: the sync depth, which a burst's size is judged by.
  // pal_v: the line's V switch (PAL). Is the line in colour?
  bool line(const Burst &b, int64_t line, float depth, bool &pal_v);

  bool on() const { return _on; }                    // colour is being decoded
  double phase() const { return _phase; }            // the reference phase after the last burst (rad) ...
  float size() const { return _size; }               // ... and the burst amplitude the colour is drawn against
  Calm calm() const;                                 // ... and how calm it is drawn
  Quiet quiet() const;                               // ... and how quiet (PictureOpts::quiet)
  // The colour path's noise, a sample, as a share of the bursts' size (rms, over the last kLines lines; 0 until
  // kMin of them are in).
  float colour_noise() const {
    return _bursts.lines >= kMin && _bursts.power > 0 ? std::sqrt(_bursts.noise / _bursts.power) : 0;
  }
  float err() const { return _err; }                 // the bursts' mean |phase error| against the reference (rad)

private:
  // What a line's burst is taken for.
  //  each: the reference follows every burst (the sync is clean, and the bursts too where they could be averaged);
  //  cut:  the same, and there is no colour to be had (the sync is noisy, and the bursts cannot be averaged);
  //  mean: the reference follows the mean of many lines' bursts (see above): NTSC with the hold, the sync noisy or the
  //        bursts not clean.
  enum class Way { each, cut, mean };
  Way way() const {
    const bool can_mean = _can_average && !_pal;
    const bool each = !_noise.noisy && (!can_mean || _bursts.clean);
    return each ? Way::each : can_mean ? Way::mean : Way::cut;
  }

  static constexpr float kSnrOff = 12, kSnrOn = 16;
  static constexpr int kLines = 128, kMin = 32;
  static constexpr float kOn = 0.4f, kOff = 0.25f;
  static constexpr double kStep = 0.05, kDrift = 0.0005;
  // Line by line (Way::each, Way::cut): the reference follows each burst by kEachStep of its error, and its drift by
  // kEachDrift of it; PAL's two lines' bursts together (see the top) by half of each.
  static constexpr double kEachStep = 0.2, kEachDrift = 0.01;
  static constexpr double kPairStep = kEachStep / 2, kPairDrift = kEachDrift / 2;
  static constexpr double kDriftMost = 0.3;  // rad a line: 750 Hz off the nominal subcarrier (see the top)
  static constexpr int kFade = 12000;        // lines (3/4 s): a mean without the bursts for longer is no fade
  static constexpr float kNoise = 0.3f;
  static constexpr float kBurstOn = 3, kBurstOff = 2;  // the bursts' power over the colour path's noise (see above)
  // The bursts' power and the colour path's noise over them, each the mean of the last kLines lines (of `lines` so
  // far), and whether that is clean enough for line by line (see above).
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
  static constexpr Calm kMeanCalm{0.1f, 3};  // Way::mean's colour is drawn this calm
  // A moderately noisy signal's colour, line by line still (Way::each), is drawn calm too (NTSC), the more the
  // noisier the sync: not at all at a sync snr of kEachHi and over, at the most (kEachCalm) at kEachLo and under.
  // Measured on a still scene against the mean of 200 of its pictures (its true colours): one recording at sync
  // snr 27 had its colour error go from 13.1 to 5.2 at that strength (stronger smoothing gained little more and
  // blurred more), a clean one with noise added from 13.7 to 5.3 at snr 29 and from 8.2 to 3.8 at 44, while the
  // blur at colour edges doubles (2.9 to 5.7) at any snr. A clean signal (snr 57 there) keeps its sharp colour.
  static constexpr Calm kEachCalm{0.3f, 2};
  static constexpr float kEachHi = 50, kEachLo = 30;
  // Quiet goes by the colour's own noise, which the sync does not show: an FM signal's noise grows with the
  // frequency, and the colour sits at the top of the band. A signal whose sync reads 110 to 140 (the quad 90 m off on
  // 10 mW; kEachHi is 50) has a sky mottled purple and green by it, 2.5 to 4 levels of 255 from picture to picture,
  // where the same sky has 1 with the quad close by. Not at all with the noise under kQuietLo of the bursts' size (the
  // close signal reads 0.053, 0.047 to 0.067 as it goes), whole from kQuietHi (0.075 at a sync snr of 140).
  static constexpr float kQuietLo = 0.055f, kQuietHi = 0.067f;
  static constexpr float kQuietShare = 0.3f;  // the line's own share down the field, quiet whole

  // Way::mean: the last kLines bursts (of `lines` so far), each turned back by the reference predicted for its
  // line: their mean, and the means of their sizes and of the colour path's noise over them (a sample: mean square).
  struct BurstsMean {
    std::complex<float> z{};
    float size = 0, noise = 0;
    int lines = 0;
    int lost = 0;  // for how many lines it has not held the bursts (kFade: that many or more)
    void add(std::complex<float> d, float mag, float line_noise) {
      lines = std::min(lines + 1, kLines);
      const float a = 1.f / static_cast<float>(lines);
      z += a * (d - z);
      size += a * (mag - size);
      noise += a * (line_noise - noise);
      lost = coherence() > kOff ? 0 : std::min(lost + 1, kFade);
    }
    bool known() const { return lines >= kMin; }  // there is a mean to go by
    // How much of the bursts is left in it (see the top); 0 until it is known.
    float coherence() const { return known() && size > 0 ? std::min(1.f, std::abs(z) / size) : 0; }
    // The drift follows it: while it holds the bursts, and again once that is no fade (see the top).
    bool leads() const { return lost == 0 || lost == kFade; }
  };

  // The reference's drift follows a phase error of e rad, found on line `line` (before note() has it): by e over
  // the lines since the last burst, and kept within kDriftMost (see the top).
  void drift(double e, int64_t line) {
    const double lines = static_cast<double>(std::max<int64_t>(1, line - _last_line));
    _dphi = std::clamp(_dphi + e / lines, -kDriftMost, kDriftMost);
  }
  bool follow_mean(std::complex<float> b, float mag, float nv, double pred, int64_t line);
  void note(int64_t line, std::complex<float> d, float mag, float e);
  bool killer(bool ok);

  bool _can_average;
  bool _pal = false;
  NoisyLatch _noise{kSnrOff, kSnrOn};  // the sync is too noisy for a line's burst
  double _phase = 0, _dphi = 0;  // the reference phase (rad) and its drift per line
  int64_t _last_line = -1;       // the line of the last burst (-1: none yet) ...
  std::complex<float> _last_d{};  // ... and that burst, against the reference predicted for its line
  float _mag = 0, _err = 1;      // the bursts' amplitude (MHz) and mean |phase error| (rad), smoothed
  float _size = 0;
  float _snr = 0;                // the sync's snr lately (0: not known)
  bool _on = false;
  int _good = 0;                 // the colour killer's count: up with a good burst, down two with a bad one
  BurstsOverNoise _bursts;
  bool _mean = false;            // the last burst was taken by Way::mean, into ...
  BurstsMean _avg;               // ... the mean of the bursts since that began
};

}  // namespace kp
