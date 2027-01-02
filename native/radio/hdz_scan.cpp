#include "hdz_scan.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <string_view>

#include "band.h"
#include "hdz.h"
#include "log.h"
#include "mode.h"

namespace kp {

bool hdz_worth_trying(const std::vector<float> &db) {
  size_t seen = 0, over = 0;
  for (float v : db)
    if (v > BandMap::kNone) seen++, over += v >= kHdzMinDb;
  return seen == 0 || over >= kHdzShare * seen;
}

std::vector<HdzTry> hdz_tries(const BandMap &band) {
  std::vector<HdzTry> out;
  for (const auto &ch : kHdzChannels) {
    double first = 0;
    std::vector<float> db = band.get(ch.hz - kHdzLook, ch.hz + kHdzLook, &first);
    if (!hdz_worth_trying(db)) continue;
    db.erase(std::remove_if(db.begin(), db.end(), [](float v) { return v <= BandMap::kNone; }), db.end());
    float level = 0;
    if (!db.empty()) {
      std::nth_element(db.begin(), db.begin() + db.size() / 2, db.end());
      level = db[db.size() / 2];
    }
    out.push_back({ch, level});
  }
  return out;
}

std::optional<Pilot> try_hdz(const HdzTry &t, const std::vector<std::complex<float>> &x, double centre_hz,
                             int64_t now_ms) {
  // the samples as the decoder takes them: int16 I, Q, the 12-bit value x 16
  std::vector<int16_t> iq(2 * x.size());
  for (size_t i = 0; i < x.size(); i++) {
    iq[2 * i] = static_cast<int16_t>(std::lround(x[i].real()) * 16);
    iq[2 * i + 1] = static_cast<int16_t>(std::lround(x[i].imag()) * 16);
  }
  const double shift_hz = t.ch.hz - centre_hz;
  // the band first (a front end locks only to its own band's symbols): what the capture's first 3.3 ms show, the wide
  // band if they show neither
  const size_t probe = std::min(x.size(), hdz::BandProbe::kPairs);
  const hdz::Band band = hdz::band_shown(probe, [&](size_t i) { return x[i]; }).value_or(hdz::Band::Wide);
  // (bad blocks hidden and the adapter's DC filter undone, as the watch has it)
  hdz::Decoder decoder({.offset_hz = shift_hz, .band = band, .hide = true, .dc_corner_hz = hdz::kDcCornerHz});
  Still still;
  decoder.push(iq.data(), x.size(), [&](const uint8_t *rgbx, const hdz::Mode &m) {
    const char *shape = hdz::picture_aspect(m, decoder.osd());
    still = still_of(rgbx, m.w, m.h, shape && std::string_view(shape) == "16:9" ? 16 / 9. : 4 / 3.);
  });
  const hdz::Status st = decoder.status();
  KP_LOGI("scan: HDZero %s %.0f MHz (carrier %+.2f MHz of the centre%s) -> %s evm %.1f dB", t.ch.name, t.ch.hz / 1e6,
          shift_hz / 1e6, band == hdz::Band::Narrow ? ", narrow band" : "", st.locked ? "HDZERO" : "no lock", st.evm_db);
  if (!st.locked) return std::nullopt;
  Pilot pl;
  pl.kind = Kind::Hdz;
  pl.mhz = t.ch.hz / 1e6;
  pl.name = t.ch.name;
  pl.std_name = "HDZero";
  pl.snr_db = t.level_db;
  pl.evm_db = static_cast<float>(st.evm_db);
  pl.seen_ms = now_ms;
  pl.band = band;
  if (!still.empty()) pl.still = std::make_shared<const Still>(std::move(still));
  return pl;
}

}  // namespace kp
