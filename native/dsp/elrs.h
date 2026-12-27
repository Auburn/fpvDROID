// fpvDROID: ExpressLRS 2.4 GHz links, as the Spectrum tab would mark them. ELRS sends short packets on narrow
// channels and hops: on LoRa (the modes up to 500 Hz) each packet is a run of chirps 812.5 kHz wide, a few packets on
// one channel of 2400.4 + n MHz before it moves to another. Measured 2026-12-27 on a recording of a 250 Hz link
// (10 mW, 2 m) with the 8812BU at 2442 MHz, 40 MS/s: packets of ~3.4 ms every 4 ms, 4 on a channel (16 ms), 19
// channels within the 40 MHz seen in one second, every one of them within 0.2 MHz of that grid; chirps of ~79 us (SF6
// at 812.5 kHz).
//
// So a link is told by how its bursts fall in time and frequency, not by one look at the spectrum: narrow bursts
// (ElrsBurst: 0.45 to 1.5 MHz wide, a few slices of 0.1 ms and more) that come back on one channel at a steady
// period, a few times, then on another, and on the ELRS grid. What else is narrow at 2.4 GHz is told apart by that
// too: a dongle that bursts on one frequency (one was in the same recording, 300 us every 8 ms at 2448 MHz) never
// hops, Bluetooth hops every 625 us slot on 2402 + n MHz, and Wi-Fi is 20 MHz wide.
//
// On that recording the finder reads 249.9 Hz, 4 packets a hop, 32 of the 34 channels the span holds by the 2 s
// mark; on one made there half an hour before with the link off (Wi-Fi, the dongle), nothing in 3 s (kp_elrs).
#pragma once
#include <cstddef>
#include <optional>
#include <vector>

#include "fourier.h"
#include "iq_block.h"

namespace kp {

// The ELRS 2.4 GHz channel grid: 2400.4 + n MHz.
constexpr double kElrsGridMhz = 2400.4;

// One burst: a narrow signal that stood on one frequency for a while.
struct ElrsBurst {
  double t_us = 0;    // when it began (the time add() was given)
  double dur_us = 0;  // how long it lasted, in whole slices
  double mhz = 0;     // its centre (power-weighted)
  float peak_db = 0;  // its strongest slice's strongest bin, over that slice's floor
  int slices = 0;     // dur_us in slices
};

// A link the bursts say is ELRS.
struct ElrsLink {
  double rate_hz = 0;        // packets a second: one over the period on one channel (250)
  double packet_us = 0;      // how long a packet is on the air (the median burst)
  int packets_per_hop = 0;   // packets on one channel before it moves on (the commonest dwell seen)
  int channels = 0;          // channels of the grid it was seen on
  double lo_mhz = 0, hi_mhz = 0;  // the lowest and the highest of them
  float peak_db = 0;         // its bursts' median peak, over the floor
  std::vector<double> seen_mhz;  // the grid channels (MHz) it was seen on, in order: lo_mhz..hi_mhz ...
  std::vector<double> seen_us;   // ... and when its last burst on each began
};

// Bursts from captures, and what they say. Not thread-safe.
class ElrsWatch {
public:
  static constexpr int kN = 256;           // points an FFT: 156.25 kHz bins at 40 MS/s
  static constexpr int kSliceFrames = 16;  // frames a slice: ~0.1 ms at 40 MS/s
  static constexpr double kKeepUs = 2e6;   // bursts kept: those of the last 2 s

  ElrsWatch();
  // n samples at fs, in a row, from t_us on, the hardware centre on centre_hz; only bins within +-span_hz of it are
  // looked at. A call that follows on from the last (same fs and centre, t_us where that one ended) carries on its
  // frames and bursts; any other starts afresh (a retune, or samples lost between).
  void add(const cf *x, size_t n, double fs, double centre_hz, double span_hz, double t_us);
  // The bursts of the last kKeepUs, those still going on left out, oldest first.
  const std::vector<ElrsBurst> &bursts() const { return _bursts; }
  // What they say: a link, or none. Only a link on the air now: one with a burst on its channels in the last
  // kFreshUs of what was added. Its seen_mhz are those channels alone, so that what was found from bursts older than
  // that is not taken as seen again (the transmitter off, the bursts of the last kKeepUs would say so for 2 s).
  static constexpr double kFreshUs = 0.3e6;
  std::optional<ElrsLink> link() const;
  void reset();

private:
  struct Open {  // a burst still going on
    double t0_us, last_us, fsum, wsum;
    float peak;
    int slices;
  };
  void slice(double t_us);
  void close_all();
  void close(const Open &o);

  Fft _fft;
  std::vector<float> _win;
  std::vector<cf> _carry, _tmp;  // samples short of a frame, from the last call; one frame's FFT
  std::vector<float> _acc;       // the slice so far, bin by bin
  int _frames = 0;               // frames in _acc
  double _fs = 0, _centre = 0, _span = 0, _next_us = -1, _slice_t0 = 0;
  std::vector<Open> _open;
  std::vector<ElrsBurst> _bursts;
};

// Of the bursts (oldest first), a link, or none: elrs.cpp has the rules.
std::optional<ElrsLink> find_elrs(const std::vector<ElrsBurst> &bursts);

}  // namespace kp
