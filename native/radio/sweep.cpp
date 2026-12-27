#include "sweep.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <sstream>

namespace kp {

std::vector<double> Sweep::plan(double lo_hz, double hi_hz, int grid) {
  if (is24(hi_hz)) return plan24(grid);
  std::vector<double> p;
  const double first = std::round((lo_hz + (grid ? 0 : kStep / 2)) / 5e6) * 5e6;
  for (double c = first; p.empty() || c - kStep / 2 < hi_hz; c += kStep) p.push_back(c);
  return p;
}

void Sweep::start(double lo_hz, double hi_hz) {
  const bool at24 = is24(std::max(lo_hz, hi_hz));
  _lo = std::clamp(std::min(lo_hz, hi_hz), at24 ? kBand24Lo : kBandLo, at24 ? kBand24Hi : kBandHi);
  _hi = std::clamp(std::max(lo_hz, hi_hz), at24 ? kBand24Lo : kBandLo, at24 ? kBand24Hi : kBandHi);
  _grid = 0;
  _passes = 0;
}

StepFindings StepAnalysers::step(const std::vector<cf> &iq, double fs, double centre_hz, double edge_hz,
                                 bool in_a_row) {
  StepFindings f;
  f.centre_hz = centre_hz;
  f.fs = fs;
  f.edge_hz = edge_hz;
  _psd.reset();
  _psd.add(iq.data(), iq.size());
  f.spectrum = smooth_db(_psd.db(), fs / _psd.size());
  _grid.build(iq.data(), iq.size(), fs, edge_hz);
  f.digital = _digital.step(f.spectrum, _grid, centre_hz, edge_hz, in_a_row);
  // the bins handed on reach half a step either side: a pass measures every frequency once
  f.bursts = measure_bursts(_grid, centre_hz, Sweep::kStep / 2);
  return f;
}

BandPicture::BandPicture()
    : _band(Sweep::kBandLo, Sweep::kBandHi, Sweep::kBandBin),
      _band24(Sweep::kBand24Lo, Sweep::kBand24Hi, Sweep::kBandBin, kBand24Weight),
      _wifi(Sweep::kBandLo, Sweep::kBandHi, Sweep::kBandBin) {}

void BandPicture::sweep_started(double lo_hz, double hi_hz, int64_t now_ms) {
  band_at(hi_hz).forget(lo_hz, hi_hz, now_ms - Sweep::kStaleMs);
  _digital.forget(lo_hz, hi_hz, now_ms - Sweep::kStaleMs);
  _wifi.forget(lo_hz, hi_hz, now_ms - Sweep::kStaleMs);
  _lo = lo_hz;
  _hi = hi_hz;
}

void BandPicture::add(const StepFindings &f, int64_t now_ms) {
  _band.add(f.spectrum, f.fs, f.centre_hz, f.edge_hz, now_ms);
  _digital.add(f.digital, now_ms);
  // Over the step's whole reach, which goes past the ends of the sweep's span: a signal centred just outside it is
  // judged by the step at that end, and goes the same way.
  _digital.forget(f.centre_hz - f.edge_hz, f.centre_hz + f.edge_hz, now_ms - DigitalMap::kKeepMs);
  double first_hz = 0;
  const std::vector<float> db = _band.get(_lo, _hi, &first_hz);
  _wifi.add(f.bursts, _lo, _hi, find_carriers(db, first_hz, _band.bin_hz()), now_ms);
}

void BandPicture::add_levels(const std::vector<float> &sm, double fs, double centre_hz, double edge_hz, int64_t now_ms) {
  band_at(centre_hz).add(sm, fs, centre_hz, edge_hz, now_ms);
}

void BandPicture::set_elrs(const std::optional<ElrsLink> &link, int64_t now_ms) {
  _now_ms = now_ms;
  if (link) {
    _elrs = link;
    _elrs_ms = now_ms;
    for (double mhz : link->seen_mhz) _elrs_seen[std::lround(mhz - kElrsGridMhz)] = now_ms;
  } else if (now_ms - _elrs_ms > kElrsHoldMs) {
    _elrs.reset();
    _elrs_seen.clear();
  }
  for (auto it = _elrs_seen.begin(); it != _elrs_seen.end();)
    it = now_ms - it->second > kElrsTickMs ? _elrs_seen.erase(it) : std::next(it);
}

BandPicture::Look BandPicture::look(double lo_hz, double hi_hz, double at_hz, double at_width_hz,
                                    uint64_t sweeps) const {
  Look l;
  l.at_hz = at_hz, l.at_width_hz = at_width_hz, l.sweeps = sweeps;
  const BandMap &band = band_at(hi_hz);
  l.bin_hz = band.bin_hz();
  l.db = band.get(lo_hz, hi_hz, &l.first_hz);
  for (const Carrier &c : find_carriers(l.db, l.first_hz, l.bin_hz)) l.carriers.push_back({c, nullptr});
  // digital video: each verdict's block, and the carrier digital_for gives it to
  for (const auto &d : _digital.all()) {
    const double lo = d.centre_hz - d.width_hz / 2, hi = d.centre_hz + d.width_hz / 2;
    // A video link sends all the time it is on (DJI's frame with no goggles linked, which upstream measured too, is
    // not told apart from its frame with video).
    if (hi > lo_hz && lo < hi_hz) l.signals.push_back({lo, hi, digital_code(d.kind), digital_label(d.kind), true});
  }
  for (Look::Seen &c : l.carriers)
    if (const DigitalSignal *d = digital_for(_digital.all(), c.carrier)) c.kind = digital_code(d->kind);
  // Wi-Fi: each network that reaches into lo..hi, active once seen in use, and the carrier a busy one makes
  const std::vector<WifiNet> nets = _wifi.networks(lo_hz, hi_hz);
  for (const auto &n : nets) l.signals.push_back({n.lo_mhz * 1e6, n.hi_mhz * 1e6, "wifi", n.label(), n.busy});
  for (Look::Seen &c : l.carriers)
    if (!c.kind && wifi_for(nets, c.carrier)) c.kind = "wifi";
  // ELRS: the channels its link has been seen on, half a channel either side
  if (_elrs && Sweep::is24(hi_hz)) {
    const double lo = (_elrs->lo_mhz - 0.5) * 1e6, hi = (_elrs->hi_mhz + 0.5) * 1e6;
    char label[32];
    std::snprintf(label, sizeof label, "ELRS %.0f Hz", _elrs->rate_hz);
    if (hi > lo_hz && lo < hi_hz) l.signals.push_back({lo, hi, "elrs", label, true});
    for (const auto &[c, t] : _elrs_seen) {
      const double mhz = kElrsGridMhz + c;
      if (mhz * 1e6 >= lo_hz && mhz * 1e6 <= hi_hz) l.elrs_seen.push_back({mhz, float(_now_ms - t) / 1000.f});
    }
  }
  std::sort(l.signals.begin(), l.signals.end(), [](const Signal &a, const Signal &b) { return a.lo_hz < b.lo_hz; });
  return l;
}

std::string BandPicture::Look::json() const {
  std::ostringstream o;
  o.setf(std::ios::fixed);
  o.precision(1);
  o << "{\"first_mhz\":" << first_hz / 1e6 << ",\"bin_mhz\":" << bin_hz / 1e6 << ",\"at_mhz\":" << at_hz / 1e6
    << ",\"at_width_mhz\":" << at_width_hz / 1e6 << ",\"sweeps\":" << sweeps << ",\"db\":[";
  for (size_t i = 0; i < db.size(); i++) {
    if (i) o << ',';
    if (db[i] == BandMap::kNone || !std::isfinite(db[i])) o << "null";
    else o << db[i];
  }
  o << "],\"carriers\":[";
  for (size_t i = 0; i < carriers.size(); i++) {
    const auto &[c, kind] = carriers[i];
    o << (i ? "," : "") << "{\"mhz\":" << c.mhz << ",\"width\":" << c.width_mhz << ",\"snr\":" << c.snr_db;
    if (kind) o << ",\"kind\":\"" << kind << "\"";
    o << "}";
  }
  o << "],\"signals\":[";
  for (size_t i = 0; i < signals.size(); i++) {
    const auto &s = signals[i];
    o << (i ? "," : "") << "{\"lo_mhz\":" << s.lo_hz / 1e6 << ",\"hi_mhz\":" << s.hi_hz / 1e6 << ",\"kind\":\""
      << s.kind << "\",\"label\":\"" << s.label << "\",\"active\":" << (s.active ? "true" : "false") << "}";
  }
  o << "],\"elrs_seen\":[";
  for (size_t i = 0; i < elrs_seen.size(); i++)
    o << (i ? "," : "") << "{\"mhz\":" << elrs_seen[i].mhz << ",\"age\":" << elrs_seen[i].age_s << "}";
  o << "]}";
  return o.str();
}

}  // namespace kp
