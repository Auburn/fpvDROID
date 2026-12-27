// SPDX-License-Identifier: GPL-2.0-or-later
//
// A 20 MHz link's bursts, from the adapter's samples to the soft bits Wide5 (wide5.h) reads. Brought to 22.4 MS/s the
// symbols are 2048 samples with a prefix of 128 (10937.5 Hz a tone), tones -864..864 but the middle one. A burst is a
// preamble that ends in two equal training symbols (without prefix, the even tones), then 26 symbols: two of header and
// twice twelve of video. Of each symbol's tones every ninth is a pilot's place (192 of them, 96 sending), the other 1536
// carry data. The numbers are those of mh1412's study of the AR8030; the code is our own.
#pragma once
#include <complex>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <vector>

#include "pool.h"

namespace ar8030 {

class Phy20 {
public:
  static constexpr int kSize = 2048, kPrefix = 128, kSymbol = kSize + kPrefix, kEdge = 864, kTones = 2 * kEdge;
  static constexpr int kRows = 26, kData = 1536, kHalfRows = 12, kSoft = kHalfRows * kData * 4;
  static constexpr double kRate = 22.4e6, kSignalHz = 5839.065e6;

  struct Burst {
    double time = 0;      // seconds from the first sample fed
    float coherence = 0;  // how well the worst symbol's pilots agreed (1: perfectly)
    float level = 0;      // its rms on the stronger antenna, in the samples' units
    std::vector<int8_t> soft[2];  // the two halves, positive for a 1
  };
  using Sink = std::function<void(const Burst &)>;

  // width: the link's, 20 or 40 MHz. A 40 MHz link sends the 20 MHz signal twice as fast, so it is read as that with
  // every rate and frequency halved: it needs samples at 40 MS/s. (NOT TRIED on a real 40 MHz signal.)
  // centre_hz: what the samples are tuned to. rate: of the samples fed, 20 or 40 MS/s. (The signal is 18.9 MHz wide: at
  // 20 MS/s what runs past one edge of the band comes in at the other, and the mixer puts it back.)
  Phy20(double centre_hz, double rate, int width = 20);
  // Samples of the two antennas, in step (b may be null).
  void feed(const std::complex<float> *a, const std::complex<float> *b, size_t n, const Sink &sink);
  // Bursts are demodulated several at once, so one may reach the sink during a later feed(). This waits for those still
  // under way (for the end of a recording).
  void flush(const Sink &sink) { deliver(sink, 0); }
  // One stretch of samples that holds one burst, from a little before its start. False: not one that can be read.
  bool demodulate(const std::complex<float> *a, const std::complex<float> *b, size_t n, Burst &out);
  uint64_t bursts() const { return _bursts; }
  uint64_t unread() const { return _unread; }

private:
  using cf = std::complex<float>;
  struct Channel {
    std::vector<cf> undo;      // for each tone, what its received value is multiplied by
    std::vector<float> weigh;  // and how much this antenna's word counts there
  };
  struct Read {
    float coherence = 0, level = 0;
    double offset = 0;  // the frequency offset it was read at, Hz
    std::vector<cf> tones;
  };
  Read acquire(const cf *a, const cf *b, size_t n, double near) const;  // near: the offset of the bursts before
  bool finish(Read &read, Burst &out);
  void deliver(const Sink &sink, size_t keep);  // the finished ones in order; waits while more than keep remain
  void bring(const cf *x, size_t n, std::vector<cf> &y) const;
  bool timing(const std::vector<cf> (&y)[2], int antennas, int &start, double &offset) const;
  float read(const std::vector<cf> (&y)[2], int antennas, int start, double offset, std::vector<cf> &tones) const;
  void middle(std::vector<cf> &tones);
  void soften(const std::vector<cf> &tones, Burst &out) const;

  double _fast;          // how many times faster than a 20 MHz link's the signal is: 1 or 2
  double _rate, _shift;  // the samples' rate and the signal's centre against the tuning, both divided by _fast
  int _dc;               // the tone the adapter's own DC falls on
  int _up;               // the resampler: this many out for every 25 in
  int _step = 0;         // samples in a power reading
  double _offset = 0;    // the frequency offset the last burst was read at
  std::vector<float> _phases;  // the resampler's taps, a phase of the 14 after another
  std::vector<cf> _mixer;      // takes the signal to 0 Hz; the mixer's 5 kHz steps are left to the offset search
  // the adapter's DC filter turns and weakens the tones beside it: followed from burst to burst
  std::vector<std::complex<double>> _fourth;
  std::vector<double> _power, _count;
  std::vector<cf> _a, _b;
  uint64_t _base = 0, _next = 0, _on_at = 0, _bursts = 0, _unread = 0;
  bool _on = false, _seen_off = false;
  int _quiet = 0;
  std::vector<float> _run;  // the power readings since _on_at
  std::vector<float> _levels;
  size_t _level_at = 0;
  float _threshold = 1e9f;
  std::vector<std::pair<uint64_t, uint64_t>> _pending;
  // bursts being demodulated, oldest first. Last of all: leaving waits for them, while what they read is still there.
  static constexpr size_t kAhead = 8;
  std::deque<std::pair<double, Job<Read>>> _ahead;
};

}  // namespace ar8030
