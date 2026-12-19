// Diversity "Best": of the adapter's two antennas, one at a time through the one-antenna decoder.
//
// A change of antenna is not free here: the equalizer's channel is the old antenna's for 32 symbols around it
// and the frame it falls in is damaged (README.md "Best antenna"). So the antenna in use is kept while the
// front end reads it clean, however strong the other is; while it is weak, or nothing is locked, the stronger
// one is taken, with no minimum time on either (a fade is as short as a frame).
//
// "Stronger" is each antenna's power over its own noise floor, not its power alone. The two paths need not have the
// same floor: on the phone's adapter path B's sat 4.6 dB under A's to 2 dB over it (2026-11-28/29, by which antennas
// were on: at these gains part of the floor is what the antenna hears), on the PC's 0.1 to 2 dB under. Weak, the
// power is mostly noise, so on power alone the path with the higher floor was taken whatever its signal: on the phone's
// weak recordings with B's floor 3.5 dB under, power and power over the floor took different antennas in 21 to 46 % of
// the stretches looked at. The floor is read where the band is empty: a small spectrum of every eighth block's first
// kSpec pairs of each path, and of its bins the kQuiet quietest (outside the DC's bins and the stream's edges; a wide
// band leaves 13 of the 40 MHz empty, a narrow one 23). Both paths are read at the same instants, so a change of the
// gain, the same on both, moves their floors alike and not the choice.
// With nothing on air the two come out alike, and the antenna in use is kept.
#pragma once
#include <complex>
#include <cstddef>
#include <cstdint>

#include "resample.h"

namespace hdz {

class AntennaSelect {
 public:
  static constexpr int BLOCK = 4096, STAT = BLOCK / 8;  // pairs per decision (0.1 ms); pairs of each block measured
  // weak: the reading under which the antenna may be left; how much more power over its floor the other must have,
  // dB; the power's smoothing per block (0.8 ms)
  static constexpr float kWeakDb = 20, kStepDb = 1.5f, kSmooth = 1.f / 8;
  // the floor: read every kFloorEvery blocks (0.8 ms), from that block's first kSpec pairs (of its first STAT), by an
  // FFT of kFft points (625 kHz bins at 40 MS/s); the mean of kQuiet bins; bins left out each side of 0 Hz and at
  // each edge of the stream; its smoothing per read (6.4 ms). Floors change slowly: read every block, they cost the
  // PC 0.45 ns a pair (the selector's own work was 1.1)
  static constexpr int kFloorEvery = 8, kSpec = 256, kFft = 64, kQuiet = 12, kDcBins = 1, kEdgeBins = 3;
  static constexpr float kFloorSmooth = 1.f / 8;
  AntennaSelect();
  // a, b: the same `pairs` instants of each antenna as the adapter sent them (B not yet delayed), int16 I, Q.
  // Leaves in `a` the receiving antenna's samples, its own offset taken out (A's is about (-9, +4) LSB and B's
  // (+4.5, +3) in the phone's recordings: a change of antenna would be a step the resampler's one running mean is
  // wrong about for milliseconds); `b` is used as scratch.
  // locked, reading_db: the front end's state now (Status::locked, Status::ant_snr_db[0]).
  // State carries across calls: any chunking gives the same output (for the same locked and reading_db).
  void process(int16_t *a, int16_t *b, size_t pairs, bool locked, float reading_db);
  int active() const { return sel_; }  // 0 = A, 1 = B
  uint64_t switches() const { return switches_; }
  // Each antenna's noise floor as read (the mean power of a quiet bin, the window's gain out; 0: none yet), and its
  // power over it, dB (0 before both are known): for the tools and the tests.
  double floor(int t) const { return floor_[t]; }
  double over_floor_db(int t) const;

 private:
  void block_done(bool locked, float reading_db);
  void read_floors();

  AntennaPrep prep_;  // B lined up with A, receiving or not: a symbol sits at the same samples on both
  int fill_ = 0;      // pairs of the current block done
  int sel_ = 0;
  uint64_t switches_ = 0;
  int blocks_ = 0;    // blocks summed, up to 64
  // per antenna. This block's first STAT pairs: sum of I, of Q, of I^2 + Q^2
  int64_t si_[2] = {}, sq_[2] = {}, sp_[2] = {};
  double mi_[2] = {}, mq_[2] = {};   // the offset: the mean of each block, a running mean of 64 (as the Resampler's)
  int di_[2] = {}, dq_[2] = {};      // the same, rounded, as it was when the current block began
  double pw_[2] = {};                // power with the offset out, smoothed
  // the floor: blocks done (which are read); a block's first kSpec pairs of each antenna; the window, twiddles and
  // bit-reversed order; each bin's power, smoothed (per antenna, 0 Hz at bin 0); the floor
  uint64_t block_n_ = 0;
  std::complex<float> spec_in_[2][kSpec];
  float win_[kFft];
  std::complex<float> tw_[kFft / 2];
  int rev_[kFft] = {};
  float bins_[2][kFft] = {};
  double floor_[2] = {};
  bool floors_ = false;  // bins_ hold a read
};

}  // namespace hdz
