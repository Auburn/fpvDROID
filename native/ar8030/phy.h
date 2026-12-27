// SPDX-License-Identifier: GPL-2.0-or-later
//
// An fpvOS air unit's video bursts, received by a listener of its own (the Wi-Fi adapter, both antennas): found by
// their power, brought to the signal's own rate, demodulated, and cut into the two blocks of bits each one carries.
// Worked out from recordings of an AR8030 link (5839 MHz); nothing here talks to the AR8030.
//
// A 5 MHz link is read from 20 MS/s, as told below. A 10 MHz link (MCS 6 and 8) from 40 MS/s, with the adapter tuned
// so that its DC point is outside the signal (5830 MHz): the same symbols at twice the rate (FFT 1024, prefix 64).
//
// A burst is about 1010 samples of preamble and 27 OFDM symbols (FFT 512, prefix 32): symbol 0 the same in every
// burst, 1 and 2 a BPSK header, 3..26 video in two blocks of 12 symbols. A video tone carries one bit, on both I and Q,
// at video MCS 0; the faster rates read (MCS 3, 5, 6, 8, 10) carry two, four or six, over fewer tones (wide5.h).
#pragma once
#include <atomic>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <future>
#include <utility>
#include <vector>

#include "decode.h"
#include "wide5.h"

namespace ar8030 {


class Phy {
public:
  static constexpr double kRate = 20e6;           // of the samples fed, for a 5 MHz link
  static constexpr double kRate10 = 40e6;         // ... and for a 10 MHz one
  static constexpr double kSignalHz = 5839.072e6;  // the signal's centre as received here
  static constexpr double kCycle = 5.6339e-3;     // seconds from one burst to the next

  struct Burst {
    double time = 0;                // seconds from the first sample fed
    float level = 0;                // its rms on the stronger antenna, in the samples' units
    bool clean[2] = {false, false};  // every data tone of the block agreed with itself
    int bad[2] = {0, 0};             // how many did not
    Bits bits[2];
    // A faster rate, and the blocks are packet[], not bits[] (bad[]: tones in doubt). unread: none that is known (bad[]
    // is then everything).
    const Wide5 *wide = nullptr;
    bool unread = false;
    Wide5::Packet packet[2];
    bool coded = false;      // a code was tried on the blocks
    int broken[2] = {0, 0};  // codewords of a block the code could not put right (-1: it cannot say yet)
    int fixed[2] = {0, 0};   // bits it did put right
    int zeros = 0;           // samples of its stretch that are exactly zero on both aerials: banks the adapter lost
    float snr_db = 0;        // the signal's strength over the noise beside it, both aerials together (5 MHz link; 0: not told)
    int turning = 0;         // whole subcarriers the header says the carrier was taken wrong by
  };
  using Sink = std::function<void(const Burst &)>;

  // centre_hz: what the samples are tuned to. shift_tones: whole subcarriers the two ends' oscillators are apart.
  // wide: the faster rates read as well (they must outlive this).
  Phy(const Layout &layout, double centre_hz, int shift_tones, std::vector<const Wide5 *> wide = {});
  // A 10 MHz link, read at the rates given (Wide5(mcs, 10); they must outlive this). rate: of the samples fed, kRate
  // (that signal is 9.7 MHz wide, so they hold all of it even where it runs past the edge of the band and comes in at the
  // other) or kRate10.
  Phy(double centre_hz, int shift_tones, std::vector<const Wide5 *> wide, double rate = kRate);
  double rate() const { return _rate; }
  // Samples of the two antennas, in step.
  void feed(const std::complex<float> *a, const std::complex<float> *b, size_t n, const Sink &sink);
  // A 10 MHz link's bursts are demodulated several at once, so one may reach the sink during a later feed(). This waits
  // for those still under way (for the end of a recording).
  void flush(const Sink &sink) { deliver(sink, 0); }
  uint64_t bursts() const { return _bursts; }
  uint64_t flown() const { return _flown; }  // of them, found where one was due, not by their power
  uint64_t odd() const { return _odd; }      // stretches of signal of no burst's length (two run together, or one cut)

private:
  bool take(uint64_t from, uint64_t to, const Sink &sink, bool due = false);
  bool read(const std::vector<std::complex<float>> &ya, const std::vector<std::complex<float>> &yb, int start,
            Burst &out) const;  // a 5 MHz link's burst
  bool demodulate(const std::vector<std::complex<float>> &ya, const std::vector<std::complex<float>> &yb, int start,
                  Burst &out, int turn_by) const;
  void wide(const std::complex<float> *symbols, const Wide5 &rate, const float *sure, Burst &out) const;
  bool read10(const std::vector<std::complex<float>> &ya, const std::vector<std::complex<float>> &yb, int start,
              Burst &out) const;  // a 10 MHz link's burst
  bool demodulate10(const std::vector<std::complex<float>> &ya, const std::vector<std::complex<float>> &yb, int start,
                    Burst &out, int turn_by) const;
  void resampler();
  void band(int group);
  int _group = 4;                    // for finding bursts: samples summed,
  std::complex<float> _band[4] = {};  // ... each first turned by this
  void deliver(const Sink &sink, size_t keep);  // the finished ones in order; waits while more than keep remain

  const Layout *_maps = nullptr;
  double _rate = kRate;  // of the samples fed
  int _up = 7;           // the resampler: this many out for every 25 in
  int _run = 72;         // ... and the taps one output takes
  bool _ten = false;  // a 10 MHz link
  mutable std::atomic<const Wide5 *> _last10{nullptr};  // the rate its last block was read at
  std::vector<std::complex<float>> _unfilter;  // for each of a 10 MHz link's tones, the adapter's DC filter undone
  std::vector<const Wide5 *> _wide;
  mutable std::atomic<const Wide5 *> _unnamed{nullptr};  // the last one read of those the header marks do not name
  std::vector<std::complex<float>> _slopes;  // the pilots' turn at each slope tried, for wide()
  double _mix_hz;
  mutable std::atomic<float> _carrier10{0};  // (the same at 10 MHz, whose bursts are read on several threads)
  // (the part of a subcarrier the two ends are apart, followed past a half: demodulate(), which several threads run)
  mutable std::atomic<float> _carrier{0};
  std::vector<float> _osc[2];  // the mixer, from the start of a burst: cos and sin
  std::vector<float> _taps;  // the resampler's filter (7 up, 25 down)
  std::vector<float> _phases;  // the same taps, those of each of the _up phases in a row, as the samples come
  std::vector<std::complex<float>> _a, _b;  // samples not yet done with
  uint64_t _base = 0;                      // index of _a[0] in all that was fed
  uint64_t _next_step = 0;                 // power measured up to here (in kStep samples)
  std::vector<float> _levels;              // recent step powers, dB: floor and signal come from these
  size_t _level_at = 0;
  float _threshold = 1e9f;
  bool _on = false, _seen_off = false;
  uint64_t _on_at = 0;
  std::vector<std::pair<uint64_t, uint64_t>> _pending;  // bursts found, waiting for the samples after them
  uint64_t _bursts = 0, _flown = 0, _odd = 0;
  uint64_t _locked = 0;  // where the last burst began; 0: none to go by
  int _misses = 0;       // cycles since one was found by its power
  // a 10 MHz link's bursts being demodulated, oldest first. Last of all: leaving waits for them, while what they read
  // is still there.
  static constexpr size_t kAhead = 3;
  std::deque<std::future<std::pair<bool, Burst>>> _ahead;
};

}  // namespace ar8030
