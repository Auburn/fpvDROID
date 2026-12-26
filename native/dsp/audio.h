// fpvDROID: a VTX's sound. It is an FM subcarrier (6.0 or 6.5 MHz) inside the composite signal, which in turn is what
// modulates the RF carrier. So: IQ -> a discriminator of its own (all of the composite, whatever the video's channel
// filter does) -> the subcarrier mixed to 0, filtered and decimated to 250 kS/s -> a second discriminator -> 15 kHz
// low-pass, de-emphasis -> 48 kHz mono. (Mixing the RF IQ itself down by 6.5 MHz does not work: the sidebands there
// move with the video's own FM. docs/audio-reception.md.)
// FrontEnd feeds this from the post-halfband, pre-video-filter IQ tap; Android consumes its mono PCM through bounded queues.
#pragma once

#include <complex>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace kp {

struct AudioOpts {
  double subcarrier_hz = 6.5e6;  // where to listen (first)
  bool scan = true;              // with no carrier there for a while: try the other of 6.0 and 6.5 MHz, and so on
  double deviation_hz = 50e3;    // the deviation that comes out as 1.0
  double deemphasis_s = 75e-6;   // 0: none. What a given VTX wants is not yet measured.
  float min_level_mhz = 0.01f;   // a subcarrier smaller than this (deviation of the RF carrier) is none. Not yet measured.
};

class AudioDemod {
public:
  static constexpr int kOutRate = 48000;
  static constexpr double kMidRate = 250e3;
  // fs: the IQ's rate, a multiple of 1 MHz from 14 MHz up (20e6: after the front end's halfband)
  explicit AudioDemod(double fs, const AudioOpts &o = {});
  // n samples of IQ, at any carrier offset and any scale; appends what they make to pcm. Blocks may be of any length.
  void feed(const std::complex<float> *x, size_t n, std::vector<float> &pcm);
  // A true discontinuity: fade out and re-prime stream filters while retaining carrier/scan qualification.
  void gap(std::vector<float> &pcm, uint64_t lost_samples = 0);
  // Full reset, used when enabling/disabling the path or constructing it.
  void reset();
  // For the player's queue: positive makes more samples (the playback clock is fast), within +-1000 ppm.
  void set_rate_ppm(double ppm);
  bool carrier() const { return _open; }
  double subcarrier_hz() const { return _fsc; }

private:
  struct Fir {  // a low-pass that keeps every m-th output
    Fir(int taps, double cutoff, double rate, int m);
    void reset();
    // n samples in; the outputs go to out (room for n / m + 1), returns how many
    int run(const float *x, int n, float *out);
    std::vector<float> h, buf;
    int m, fill = 0, skip = 0;
  };

  void tune(double hz);
  void chunk(const std::complex<float> *x, int n, std::vector<float> &pcm);
  void mid(float i, float q, std::vector<float> &pcm);  // one sample at kMidRate

  static constexpr int kChunk = 2048;
  static constexpr int kDelay = 2500;  // the sound is held back 10 ms, so that a lost carrier is muted before it is heard

  double _fs, _fsc = 0;
  AudioOpts _o;
  Fir _i1, _q1, _i2, _q2, _audio;
  std::vector<float> _cos, _sin, _delay;
  std::vector<uint8_t> _delay_bad;
  size_t _nco = 0, _at = 0;
  float _prev_r[4] = {1, 1, 1, 1}, _prev_q[4] = {0, 0, 0, 0};  // the four IQ samples before
  float _zi = 0, _zq = 0;      // the subcarrier sample before
  float _m1 = 0, _m2 = 0;      // means of the subcarrier's power and of its square
  float _held = 0, _dc = 0, _deem = 0, _gain = 0, _last = 0, _transient_gain = 1.f;
  bool _open = false;
  int _good = 0, _quiet = 0, _settle = 0, _bad = 0;
  double _pos = 0, _step;
};

}  // namespace kp
