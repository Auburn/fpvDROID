#include "hdz_scan.h"

#include <algorithm>
#include <cmath>

#include "band.h"
#include "hdz.h"
#include "log.h"
#include "scan_picture.h"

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
                             int64_t now_ms, std::vector<uint8_t> *snapshot) {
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
  hdz::Decoder decoder({.offset_hz = shift_hz, .band = band, .hide = true, .dc_corner_hz = hdz::kDcCornerHz});
  decoder.push(iq.data(), x.size(), [&](const uint8_t *rgbx, const hdz::Mode &mode) {
    if (!snapshot) return; // Match analog: keep the latest complete frame, not the first after lock.
    constexpr int snap_w = static_cast<int>(kScanPictureWidth), snap_h = static_cast<int>(kScanPictureHeight);
    snapshot->assign(static_cast<size_t>(snap_w) * snap_h * 4, 0);
    for (int y = 0; y < snap_h; ++y) {
      const int y0 = y * mode.h / snap_h, y1 = (y + 1) * mode.h / snap_h;
      for (int x0 = 0; x0 < snap_w; ++x0) {
        // Keep the 4:3 tile image undistorted: center-crop 16:9 HDZero modes before downscaling.
        const int crop_w = std::min(mode.w, mode.h * 4 / 3);
        const int crop_x = (mode.w - crop_w) / 2;
        const int x = crop_x + x0 * crop_w / snap_w, x1 = crop_x + (x0 + 1) * crop_w / snap_w;
        const int count = (x1 - x) * (y1 - y0);
        if (count <= 0) continue;
        unsigned sums[3] = {static_cast<unsigned>(count / 2), static_cast<unsigned>(count / 2),
                            static_cast<unsigned>(count / 2)};
        for (int sy = y0; sy < y1; ++sy)
          for (int sx = x; sx < x1; ++sx) {
            const uint8_t *p = rgbx + (static_cast<size_t>(sy) * mode.w + sx) * 4;
            for (int k = 0; k < 3; ++k) sums[k] += p[k];
          }
        uint8_t *d = snapshot->data() + (static_cast<size_t>(y) * snap_w + x0) * 4;
        for (int k = 0; k < 3; ++k) d[k] = static_cast<uint8_t>(sums[k] / count);
        d[3] = 255;
      }
    }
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
  // Keep the decoded frame with the pilot so Radio can expose it through the snapshot ID API.
  // The scan's caller does not need a second copy of this 240 x 180 RGBA buffer.
  if (snapshot && !snapshot->empty())
    pl.pic = std::make_shared<const std::vector<uint8_t>>(std::move(*snapshot));
  return pl;
}

}  // namespace kp
