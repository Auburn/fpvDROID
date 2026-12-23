// fpvDROID radio: the Radio's HDZero half, on the DSP thread: an HDZero watch's start, its banks to its decoder
// (hdz_watch.h) and its gain (gain_control.h, hdz_gain.h); and what the scan's last part tries for it, HDZero's
// channels worth one (hdz_scan.h). What the two systems' watches share (the bank's test, a restarted stream, the
// gain's write, the debug recording, the lost blocks) is radio.cpp's.
#include <cmath>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

#include "log.h"
#include "radio.h"

namespace kp {

namespace {
// KP_HDZ_FILL=0: banks the stream lost are left out of an HDZero watch, as they were before it stood placeholders in
// for them (HdzWatch::Setup::fill_lost): for comparing the two on a phone.
bool fill_lost_banks() {
  static const bool on = [] {
    const char *e = std::getenv("KP_HDZ_FILL");
    return !e || std::atoi(e) != 0;
  }();
  return on;
}
}  // namespace

// An HDZero watch begins: always at 40 MS/s, with nothing of analog's fallback (its lost blocks are measured for
// late_busy alone). Its decoder comes with its first bank, in the band of the scan's pilot on that channel if there is
// one, else the band watched last; a watch in the wrong band shows it (HdzWatch::band) and is made again.
void Radio::begin_watch_hdz(double hz) {
  {
    std::lock_guard<std::mutex> l(_m);
    for (const Pilot &p : _pilots.list())
      if (p.kind == Kind::Hdz && std::fabs(p.mhz - hz / 1e6) < Pilots::kSameMhz) _hdz_band = p.band;
  }
  KP_LOGI("radio: watch %.3f MHz, HDZero%s", hz / 1e6, _hdz_band == hdz::Band::Narrow ? " (narrow band)" : "");
  _fb.watch_started(now_ms(), /*may_fall_back=*/false);
  _gain.hdz_watch_started(_gain_max);
  tune(hz, 1, true, Kind::Hdz);
}

// One bank of an HDZero watch, to its decoder (hdz_watch.h): made here for the watch's first bank, and again when
// the antennas asked for change (another front end: it locks within a frame or two).
void Radio::handle_watch_hdz(Bank &b) {
  double req;
  {
    std::lock_guard<std::mutex> l(_m);
    req = _req_hz;
  }
  if (!b.tuned_to(req, kFs)) return;
  const Diversity asked = _diversity.load(), div = _paths >= 2 ? asked : Diversity::Off;
  // what this bank is to the watch's last: banks lost between the two are stood in for (HdzWatch::bank)
  const BankOrder::Step step = _watch_order.next(b.seq, b.gen);
  uint64_t missing = step.missing;
  if (!_hdz || _hdz->setup().shift_hz != b.shift_hz || _hdz->setup().antennas != div || _hdz->setup().band != _hdz_band) {
    end_watch();
    if (div != asked) KP_LOGW("radio: HDZero on one antenna (the adapter has one path)");
    KP_LOGI("radio: HDZero, carrier at %+.3f MHz of the centre %.1f MHz, %s%s", b.shift_hz / 1e6, b.centre_hz / 1e6,
            div == Diversity::Combine ? "two antennas, combined"
            : div == Diversity::Best  ? "two antennas, the better one at a time"
                                      : "one antenna",
            _hdz_band == hdz::Band::Narrow ? ", narrow band" : "");
    auto made = std::make_unique<HdzWatch>(
        HdzWatch::Setup{b.shift_hz, div, _fast_cores.load(), _hdz_band, fill_lost_banks()}, _hdz_settings, _gate.sink(),
        _gate.keeper());
    missing = 0;  // (a new decoder: this bank follows on from nothing of its own)
    KP_LOGI("radio: HDZero's resampler in %s floats", made->half_floats() ? "16-bit" : "32-bit");
    std::lock_guard<std::mutex> l(_m);
    _hdz = std::move(made);
  } else if (step.restarted) {
    stream_restarted(b, now_ms());
  }
  record_bank(b);
  hdz_gain(b, _hdz->bank(b.data, b.t_sampled, missing, b.holes));
  if (const hdz::Band band = _hdz->band(); band != _hdz->setup().band) {  // the VTX is in the other band: made again
    KP_LOGI("radio: HDZero in the %s band", hdz::band_name(band));
    _hdz_band = band;
  }
  blocks_lost(b, now_ms());  // what the stream lost while the phone was busy, for late_busy
}

// A bank of the HDZero watch and its level sums: the gain follows the level while it is left to the app, a stretch
// of the banks the chip took at the gain in use at a time (GainControl::hdz_bank, hdz_gain.h).
void Radio::hdz_gain(const Bank &b, const HdzLevel::Looked &l) {
  const double before = _gain.asked_db();
  if (!_gain.hdz_bank(b.seen(), l)) return;
  const double db = write_watch_gain();
  KP_LOGI("radio: HDZero gain %.0f -> %.0f dB (level %.0f)", before, db, _gain.hdz_read());
}

// The scan's last part: each HDZero channel the plan saw something wide on, or did not see (hdz_scan.h).
std::vector<Radio::ScanTry> Radio::hdz_scan_tries() {
  std::vector<HdzTry> tries;
  {
    std::lock_guard<std::mutex> l(_m);
    tries = hdz_tries(_band.band());
  }
  KP_LOGI("scan: HDZero, %zu of %zu channels to try", tries.size(), kHdzChannels.size());
  std::vector<ScanTry> out;
  for (const HdzTry &t : tries)
    out.push_back({t.ch.hz, [t](const std::vector<cf> &x, double centre_hz) { return try_hdz(t, x, centre_hz, now_ms()); }});
  return out;
}

}  // namespace kp
