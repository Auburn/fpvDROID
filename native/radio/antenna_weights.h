// fpvDROID radio: what each antenna's samples are multiplied by before the two are added (combine.h, combining), where
// part of the two antennas' noise is one and the same noise.
//
// It is on an RTL8812BU: the USB 3 link radiates into both receive paths (its clock's sweep is in the noise of both, with
// no antenna fitted too). MEASURED on an LG G7 on the bench and in flight, and on a Pixel 8 Pro: the paths' noise is 0.15
// to 0.97 coherent by how the phone and the adapter lie, at a phase that stays put (0.06 rad from one bank to the next
// through a flight), and the one path's noise is up to 5 dB over the other's. Weights that take the two for unrelated add
// the shared part up as they do the signal; and on a weak signal the phase between the paths, read off their whole
// correlation, is that noise's and not the signal's. The sum was then up to 3 dB worse than antenna B alone.
//
// So the weights here are the ones with the most signal for the noise that comes out with it, by what is measured:
//  - The noise, where there is nothing else: groups of a spectrum's bins well clear of the carrier, on both sides of it,
//    over ~25 ms. In the carrier's own band it is what a straight line through the groups gives.
//  - The signal, from how the two paths lie in the carrier's band: of all pairs of weights the one through which that
//    band has the most power over the noise (the principal eigenvector of the band's covariance against the noise's).
//    That takes no estimate of the signal's own power, so there is no signal too weak to go by. An antenna that has
//    faded away is not left out: its noise is still the other's in part, and that part is taken off the other.
//  - On a strong signal the shared part counts for less and less. The noise no longer shows there, and what does is a
//    reflection, which the pair with the least noise may favour over the direct ray.
//
// MEASURED (2026-12-22) by a tone the transmitter itself sends (the sync tip) against the noise beside it, on two weak
// flights: 3.1 and 2.0 dB over the weights before (each path by its amplitude over its noise); on nine older weak
// recordings of two antennas 0.1 to 12.8 dB. Within 0.4 dB of the best weights there are, in every recording but one.
// Decoded, 34 recordings of two antennas, strong and weak: 81.6 of 100 lines find their hsync for 62.1 before, and none of
// them has fewer.
#pragma once
#include <array>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "vec.h"

namespace kp {

class AntennaWeights {
public:
  using cf = std::complex<float>;
  using cd = std::complex<double>;
  struct Pair {
    cf a{0.5f, 0}, b{0.5f, 0};
  };

  // Of a block of n samples (kLeast or more) kStretches stretches of kPoints are looked at, spread over it.
  static constexpr size_t kPoints = 64, kStretches = 2, kLeast = kPoints * kStretches;
  static constexpr size_t stretch_at(size_t s, size_t n) { return (2 * s + 1) * n / (2 * kStretches) - kPoints / 2; }
  // Those samples of both paths: A's real and imaginary part, then B's. (With their DC: the bins it reaches are not used.)
  using Look = std::array<std::array<v4f, kPoints>, kStretches>;

  // fs: the stream's sample rate; carrier_hz: where in it the carrier is, from its middle
  AntennaWeights(double fs, double carrier_hz);

  // The weights at the end of the next block. Together they are of one size, and turned to be as near the last ones as
  // they can be: the stream's size and phase do not step from block to block.
  void next(const Look &x);
  // Those of the last one.
  const Pair &now() const { return _w; }

  // The delay the combiner puts between the paths (Combiner::Stats::lag): tell it before the first block it applies to.
  // It turns the phase between them, and what is known of the noise turns with it. (The signal's is found again within
  // some blocks.)
  void delayed_by(int lag);
  // That delay as the shared noise has it, which reaches both paths at once: nothing where too little of it is shared, or
  // is to be seen beside the signal.
  std::optional<int> lag_by_noise() const;

  // As of the last block: each path's signal to noise and the stream's, as powers over the whole of the stream's band;
  // B's part of the stream's signal; how coherent the paths are in the carrier's band.
  struct Reading {
    double snr_a = 0, snr_b = 0, snr = 0, b_share = 0.5, coherence = 0;
  };
  Reading reading() const;

private:
  static constexpr size_t kMostGroups = 16;
  // The noise's own delay between the paths is looked for up to so many steps either way (300 ns: Combiner::kMaxLag)
  static constexpr int kDelays = 30;
  static constexpr double kDelayStepUs = 0.01;

  // How two paths lie together: the power of each, and A times the conjugate of B.
  struct Cov {
    double aa = 0, bb = 0;
    cd ab{};
    void add(const Cov &o, double k) { aa += k * o.aa, bb += k * o.bb, ab += k * o.ab; }
    void toward(const Cov &o, double k) { aa += k * (o.aa - aa), bb += k * (o.bb - bb), ab += k * (o.ab - ab); }
    double det() const { return aa * bb - std::norm(ab); }
  };
  // ... summed up over bins, each as Look has a sample.
  struct Sum {
    v4f p{}, c{}, d{};
    void add(v4f x);
    Cov cov() const;
  };
  // A stretch of the spectrum with nothing in it but noise (it does not reach over 0 Hz).
  struct Group {
    int first, end;  // its bins
    double mhz;      // its middle, from the carrier
    Sum now;         // since the noise was last learned
    Cov noise;       // the average, as its share of all groups' power
  };

  void spectrum(const std::array<v4f, kPoints> &x);
  void learn_noise();
  bool noise_changed(const std::array<Cov, kMostGroups> &now, double total) const;
  void noise_at_carrier();
  double delay_of_noise(const std::array<cd, kMostGroups> &c, const std::array<double, kMostGroups> &w, bool quiet,
                        double *add_up) const;
  cd shared_that_counts() const;
  void solve(cd shared);

  double _fs, _carrier;  // MHz
  // the transform: its window, the bins' order, and the turns of each stage (one of span 2h has its h from [h - 1] on)
  std::array<float, kPoints> _window;
  std::array<uint8_t, kPoints> _order;
  std::array<v4f, kPoints> _turn_r{}, _turn_i{};
  std::array<v4f, kPoints> _x;    // the last spectrum
  std::vector<uint8_t> _band;     // the carrier's bins
  std::vector<Group> _groups;
  // the groups' phases undone by each delay looked for
  std::array<std::array<float, kMostGroups>, 2 * kDelays + 1> _undo_r{}, _undo_i{};

  size_t _blocks = 0;
  int _lag = 0;
  Cov _signal;            // the carrier's band, signal and noise
  double _learned = 0;    // how much has gone into the groups' averages
  double _level = 0;      // the noise in the carrier's band: the geometric mean of the paths' powers, a block's
  double _ratio = 1;      // ... A's over B's
  cd _shared{};           // ... and its coherence
  double _delay = 0;      // the shared noise's delay between the paths (radians a MHz) ...
  bool _delay_known = false;  // ... and whether that is the paths' own (kDelayKnown)
  double _over = 1;       // the band's power over the noise through the best weights, over that through the worst
  Pair _w;
};

}  // namespace kp
