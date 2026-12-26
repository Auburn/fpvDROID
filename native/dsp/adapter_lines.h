// fpvDROID: what the adapter itself adds to an antenna's samples, taken off them: by the combiner off each path
// (combine.h), or by demod() off one antenna's samples as they came (iq_block.h). It is two lines in the spectrum, and
// both stand still:
//  - The DC line, in the middle of the stream.
//  - The clock's. An RTL8812BU runs on a crystal of 40 MHz, and what leaks of that has a line at every multiple of it
//    (5760 and 5920 MHz have been seen). MEASURED on 81 antennas' recordings of R8 (an LG G7, a Pixel 8 Pro, November and
//    December 2026): at 5920.000 MHz in 63, on both antenna paths, 11 to 32 dB under the noise in 10 MHz, and its phase 5 ms
//    on what it was. (In the others a strong signal is all there is to see. Not quite still: the tuner's own rounding has it
//    turn 7 times a second, which a mean over a ms follows and one over many would not.)
//
// Beside a signal the clock's line does nothing. In a fade it is what is left that stands still from line to line, and so
// what a weak signal's carrier was followed by (carrier_lines.h), and what the two antennas had in common and were turned
// for (antenna_weights.h). On R8 it lies 3 MHz over the carrier, where white is: the picture had white bands, the levels
// went up there, the channel filter went after the levels, and once that was 5 MHz off the signal there was no picture
// however strong it was again. Two antennas combined show it most: the noise they share cancels, and the line, which does not,
// stood some 6 dB further out of the rest than on either. MEASURED on eight recordings of a flight (LG G7, 2026-12-24), from
// four places on: a picture like another receiver's of the same flight for 47 to 63 % of the time with the line in, 83 with
// it taken off, and of the rows 0.7 % white, and none. (Of the better antenna alone, Diversity "Best", 77 and 78.)
//
// The chip is tuned in steps of 5 MHz, so either line is a whole number of those from the middle of the stream, and goes
// round within eight samples (at 40 MS/s, and at 20; at a USB 2 link's 5 both are the DC). So eight sums are all it takes
// to know them, and eight numbers in turn all there is to take off.
#pragma once
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <numbers>

#include "vec.h"

namespace kp {

class AdapterLines {
public:
  using cf = std::complex<float>;
  static constexpr size_t kPlaces = 8;
  // A number for each of eight samples in turn: sample i of a stretch of the stream has place i % 8.
  struct Places {
    alignas(16) float re[kPlaces] = {}, im[kPlaces] = {};
    cf at(size_t i) const { return {re[i % kPlaces], im[i % kPlaces]}; }
    // As samples lie: real, imaginary, real, imaginary.
    Vectors<v4f, kPlaces / 2> pairs() const {
      Vectors<v4f, kPlaces / 2> p;
      for (size_t j = 0; j < kPlaces / 2; j++) p[j] = v4f{re[2 * j], im[2 * j], re[2 * j + 1], im[2 * j + 1]};
      return p;
    }
    // The n samples at x less these, into out (which may be x).
    void off(const cf *x, size_t n, cf *out) const {
      const float *in = reinterpret_cast<const float *>(x);
      float *to = reinterpret_cast<float *>(out);
      const auto own = pairs();
      size_t i = 0;
      for (; i + kPlaces <= n; i += kPlaces)
        for (size_t j = 0; j < kPlaces / 2; j++) store4(to + 2 * i + 4 * j, load4(in + 2 * i + 4 * j) - own[j]);
      for (; i < n; i++) out[i] = x[i] - at(i);
    }
  };
  // What the n samples at x add up to, each place's.
  static Places sum(const cf *x, size_t n) {
    const float *v = reinterpret_cast<const float *>(x);  // (real, imaginary, real, ...)
    v4f s[4] = {};
    const size_t whole = n - n % kPlaces;
    for (size_t i = 0; i < whole; i += kPlaces)
      for (size_t j = 0; j < 4; j++) s[j] += load4(v + 2 * i + 4 * j);
    Places p;
    for (size_t j = 0; j < 2; j++) {
      store4(p.re + 4 * j, __builtin_shufflevector(s[2 * j], s[2 * j + 1], 0, 2, 4, 6));
      store4(p.im + 4 * j, __builtin_shufflevector(s[2 * j], s[2 * j + 1], 1, 3, 5, 7));
    }
    for (size_t i = whole; i < n; i++) p.re[i - whole] += x[i].real(), p.im[i - whole] += x[i].imag();
    return p;
  }

  // The lines are taken for the mean of so many samples (0.8 ms at 40 MS/s, 13 lines of video): they stay put, and a mean
  // over less has the picture in it wherever the carrier comes near one of them.
  static constexpr size_t kOver = 32768;
  // The clock's line is taken for no larger than this, of a full scale of 1: 4 of the adapter's counts, where 1.8 is the
  // most it was seen to be. What stands still there and is larger is a strong signal's, and stays in it. (A made-up picture
  // all of one grey, its frequency on the clock's line, was up to 22 grey levels in 255 rms off without a limit, and is 0.6.)
  static constexpr double kMost = 4 / 2048.;

  // How far the clock's line nearest to centre_hz is from it: from the middle of a stream whose hardware centre that is.
  static double clock_from(double centre_hz) { return -std::remainder(centre_hz, 40e6); }

  // Of a stream at the rate fs, the clock's line so far from its middle (0: the DC line alone), its samples as large as
  // full_scale says (DecoderOpts::full_scale).
  explicit AdapterLines(double fs = 40e6, double clock_hz = 0, double full_scale = 2048)
      : _most(static_cast<float>(kMost * full_scale)) {
    const double turns = clock_hz / fs * kPlaces, whole = std::round(turns);  // (in eight samples)
    _clocked = std::fabs(turns - whole) < 1e-6 && std::fmod(whole, kPlaces) != 0;
    constexpr double k2Pi = 2 * std::numbers::pi;  // (no M_PI: other projects' code comes by this file, fpvdroid/analog.h)
    for (size_t p = 0; p < kPlaces; p++)
      _turn[p] = cf(std::polar(1., k2Pi * std::remainder(whole * static_cast<double>(p), kPlaces) / kPlaces));
  }

  // The lines in the stretch of the stream in hand.
  const Places &now() const { return _now; }
  // The first n samples of that stretch add up to `sum`: they go into the mean, which is that of all so far until there are
  // `over`, then of about as many.
  void learn(const Places &sum, size_t n, size_t over = kOver) {
    if (n == 0) return;
    _over = std::min(_over + n, over);
    cf dc{}, clock{};  // what they have that is not in the mean yet
    for (size_t p = 0; p < kPlaces; p++) {
      const cf left = cf(sum.re[p], sum.im[p]) - static_cast<float>((n + kPlaces - 1 - p) / kPlaces) * _now.at(p);
      dc += left, clock += left * std::conj(_turn[p]);
    }
    const float k = 1 / static_cast<float>(_over);
    _dc += k * dc;
    if (_clocked) _clock += k * clock;
    if (const float size = std::abs(_clock); size > _most) _clock *= _most / size;
    lay_out();
  }
  // The stretch in hand is over, n samples long, and the next one begins.
  void later(size_t n) {
    if (!_clocked || n % kPlaces == 0) return;
    _clock *= _turn[n % kPlaces];
    lay_out();
  }
  // So many samples the mean is of, up to those it is taken over.
  size_t over() const { return _over; }

private:
  void lay_out() {
    for (size_t p = 0; p < kPlaces; p++) {
      const cf v = _dc + _clock * _turn[p];
      _now.re[p] = v.real(), _now.im[p] = v.imag();
    }
  }

  float _most;  // the clock's line is no larger
  bool _clocked;
  cf _turn[kPlaces];  // how far the clock's line has turned at each place
  cf _dc{}, _clock{};  // the DC, and the clock's line at place 0
  size_t _over = 0;
  Places _now;
};

}  // namespace kp
