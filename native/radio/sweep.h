// fpvDROID radio: the Spectrum tab's sweep. The steps it retunes to, pass after pass (Sweep); what each step's capture
// is measured for, on the DSP thread (StepAnalysers); and the band picture those measures go into, as the app reads it
// (BandPicture, under the Radio's lock).
//
// Everything the sweep recognises on the air plugs in at four places: a field of StepFindings (what one step says), its
// measure in StepAnalysers::step (from the step's spectrum or its StepGrid), what is kept of it in BandPicture (added
// in add, forgotten in sweep_started), and its spans in BandPicture::Look's signals (with the carriers on them
// tagged with its kind). Radio::handle_sweep and the tests take every step the same way: StepAnalysers::step, then
// BandPicture::add.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include <map>
#include <optional>

#include "digital.h"
#include "elrs.h"
#include "spectrum.h"
#include "step_grid.h"
#include "wifi.h"

namespace kp {

// A sweep over lo..hi, pass after pass. A pass retunes every kStep, the centres on the 5 MHz grid where the chip
// puts its hardware centre, so every step is centred where it was asked to be. Passes alternate between two grids
// half a step apart: what one pass has at a step's DC point (left out of the picture) the next has 15 MHz off
// centre.
//
// Not thread-safe: the Radio keeps it under its lock (start() from the caller's thread, the passes from the DSP
// thread, passes() from the spectrum poll).
class Sweep {
public:
  // Steps this far apart: each one's +-16.5 MHz (ScanPlan::kEdge) overlaps its neighbours' by 3 MHz.
  static constexpr double kStep = 30e6;
  // The band picture (BandMap) the Radio keeps: every analog FPV channel (L1 5362 .. E8 5945) with room either side,
  // in half-MHz bins. A sweep's span is kept inside it.
  static constexpr double kBandLo = 5300e6, kBandHi = 6000e6, kBandBin = 0.5e6;
  // ... and at 2.4 GHz, for ELRS (elrs.h): its 2400.4..2479.4 MHz with room either side. A sweep that asks for a span
  // under k24Below is kept inside this one, and takes the steps of plan24.
  static constexpr double kBand24Lo = 2390e6, kBand24Hi = 2490e6, k24Below = 3000e6;
  // Its steps: three that cover the ELRS band, on grid 0 from 2398.5 to 2481.5 MHz, on grid 1 5 MHz up (the channels
  // under 2403.5 MHz then go unseen, but those at grid 0's DC points are seen).
  static std::vector<double> plan24(int grid) {
    return grid ? std::vector<double>{2420e6, 2445e6, 2470e6} : std::vector<double>{2415e6, 2440e6, 2465e6};
  }
  static bool is24(double hz) { return hz < k24Below; }
  // What a new sweep finds older than this in its span (a scan an hour back) is forgotten.
  static constexpr int64_t kStaleMs = 60000;

  // One pass over lo..hi on grid 0 or 1: at least one step.
  static std::vector<double> plan(double lo_hz, double hi_hz, int grid);

  // A new sweep over lo..hi (either order, kept inside the band picture): no pass finished, the first on grid 0.
  void start(double lo_hz, double hi_hz);
  double lo() const { return _lo; }
  double hi() const { return _hi; }
  // The steps of the pass to take now.
  std::vector<double> pass() const { return plan(_lo, _hi, _grid); }
  // The pass under way is finished: the next is on the other grid.
  void pass_done() {
    _grid ^= 1;
    _passes++;
  }
  uint64_t passes() const { return _passes; }

private:
  double _lo = kBandLo, _hi = kBandHi;
  int _grid = 0;
  uint64_t _passes = 0;
};

// What one sweep step's capture says (StepAnalysers::step), for the band picture to take in (BandPicture::add).
struct StepFindings {
  double centre_hz = 0;  // the hardware centre
  double fs = 0;         // the sample rate
  double edge_hz = 0;    // +- of the centre used
  std::vector<float> spectrum;         // the step's spectrum (Psd::db()) through smooth_db: the band picture's levels
  std::vector<DigitalSignal> digital;  // digital video whole in it, or joined with the step below (DigitalScan)
  BurstStep bursts;                    // what came and went in its 0.1 ms slices, for the Wi-Fi networks (wifi.h)
};

// The measures of a sweep's steps: the costly part, which needs a step's IQ, taken on the DSP thread with no lock held.
// A step is cut up once for every measure: its spectrum (a 1024-point Psd), smoothed once, and its StepGrid. The DSP
// thread's alone.
class StepAnalysers {
public:
  // A new sweep: no step before to join a signal with.
  void sweep_started() { _digital.reset(); }
  // One step: its capture (fs; in_a_row, or a USB 2 link's bursts, a bank each: DigitalScan::step), the hardware centre on
  // centre_hz, +-edge_hz of it used.
  StepFindings step(const std::vector<cf> &iq, double fs, double centre_hz, double edge_hz, bool in_a_row = true);

private:
  Psd _psd{1024};
  StepGrid _grid;
  DigitalScan _digital;
};

// Something the sweep has recognised on the air: a span of the band and what it is (BandPicture::Look).
struct Signal {
  double lo_hz = 0, hi_hz = 0;
  const char *kind = "";  // digital_code() for digital video, "wifi" for a Wi-Fi network
  std::string label;      // what the Spectrum tab calls it (no quotes or backslashes in it)
  bool active = true;     // in use; false: on the air but idle
};

// The band picture the Spectrum tab draws, from the steps of sweeps and of scans: the levels (BandMap, over
// Sweep::kBandLo..kBandHi) and what the sweeps have recognised in them: digital video (DigitalMap) and Wi-Fi networks
// (WifiWatch). Not thread-safe: the Radio keeps it under its lock, so that a step's levels and what it recognised go
// in together.
class BandPicture {
public:
  BandPicture();
  // A sweep over lo..hi starts: what is older than Sweep::kStaleMs there is forgotten (a scan an hour back).
  void sweep_started(double lo_hz, double hi_hz, int64_t now_ms);
  // An ELRS sweep's step: what its ElrsWatch says now. A link stays kElrsHoldMs after it was last found, so that one
  // the bursts of a pass happened to miss does not come and go. As the rest, it stays as last seen once the sweep stops.
  static constexpr int64_t kElrsHoldMs = 4000;
  // Each grid channel the link was seen on is marked for kElrsTickMs after it was last seen there (Look::elrs_seen).
  static constexpr int64_t kElrsTickMs = 3000;
  // At 2.4 GHz a step's 12 ms catches whatever hops through then, somewhere new every pass: its levels go in with this
  // weight against what is there (BandMap's new_weight), so that the picture settles over a few passes and not one.
  static constexpr float kBand24Weight = 0.2f;
  void set_elrs(const std::optional<ElrsLink> &link, int64_t now_ms);
  // A sweep step: its levels, and what it recognised. A digital verdict within the step's reach that the steps over it
  // have not found again for DigitalMap::kKeepMs goes: the levels fade by themselves, being averaged with new ones,
  // but a verdict is only ever confirmed. The step's bursts are weighed against the carriers of the sweep's span with
  // its levels in (a pilot's sidebands are not Wi-Fi). Once the sweep stops, all of it stays as last seen.
  void add(const StepFindings &f, int64_t now_ms);
  // A scan step: its spectrum through smooth_db, into the levels alone (a scan judges nothing).
  void add_levels(const std::vector<float> &sm, double fs, double centre_hz, double edge_hz, int64_t now_ms);
  // The picture over a span: its carriers are found here (find_carriers), each tagged with the kind of the signal it is
  // on, if any: a busy Wi-Fi network is a carrier of its own in the levels, which the network's signal names.
  struct Look {
    double first_hz = 0, bin_hz = 0;
    std::vector<float> db;  // over the noise floor; BandMap::kNone where nothing has been seen
    struct Seen {
      Carrier carrier;
      const char *kind;  // of the signal it is on (Signal::kind); nullptr: on none
    };
    std::vector<Seen> carriers;
    std::vector<Signal> signals;         // by where they begin
    struct ElrsSeen {
      double mhz;
      float age_s;  // since it was last seen there
    };
    std::vector<ElrsSeen> elrs_seen;     // the ELRS link's channels in the span, while it is held (kElrsTickMs)
    double at_hz = 0, at_width_hz = 0;   // the step being taken now (0: none), and what a step covers
    uint64_t sweeps = 0;                 // passes finished
    std::string json() const;            // as Radio::spectrum_json gives it (radio.h has the format)
  };
  Look look(double lo_hz, double hi_hz, double at_hz, double at_width_hz, uint64_t sweeps) const;

  const BandMap &band() const { return _band; }
  const DigitalMap &digital() const { return _digital; }
  const WifiWatch &wifi() const { return _wifi; }

private:
  BandMap _band;
  BandMap _band24;  // at 2.4 GHz (Sweep::kBand24Lo..kBand24Hi)
  BandMap &band_at(double hz) { return Sweep::is24(hz) ? _band24 : _band; }
  const BandMap &band_at(double hz) const { return Sweep::is24(hz) ? _band24 : _band; }
  std::optional<ElrsLink> _elrs;
  int64_t _elrs_ms = 0;  // when it was last found
  std::map<long, int64_t> _elrs_seen;  // grid channel (MHz over kElrsGridMhz) -> when its link was last seen there
  int64_t _now_ms = 0;  // the last set_elrs's time, which Look's ages count from
  DigitalMap _digital;
  WifiWatch _wifi;
  double _lo = Sweep::kBandLo, _hi = Sweep::kBandHi;  // the sweep's span (sweep_started): the carriers Wi-Fi is weighed against
};

}  // namespace kp
