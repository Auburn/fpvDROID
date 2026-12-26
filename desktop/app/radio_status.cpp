// fpvDROID desktop: what the radio said at one poll. See radio_status.h.
#include "radio_status.h"

#include <algorithm>

#include "json.h"

namespace kp::desk {

namespace {
int small(const Json &v, int otherwise = 0) {
  return static_cast<int>(std::clamp<int64_t>(v.whole(otherwise), INT32_MIN, INT32_MAX));
}

std::optional<RadioStatus::Mode> mode_of(const std::string &name) {
  using Mode = RadioStatus::Mode;
  if (name == "idle") return Mode::Idle;
  if (name == "scan") return Mode::Scan;
  if (name == "watch") return Mode::Watch;
  if (name == "test") return Mode::Test;
  if (name == "sweep") return Mode::Sweep;
  return std::nullopt;
}

std::optional<RadioStatus::Stopped> stopped_by(const std::string &name) {
  using Stopped = RadioStatus::Stopped;
  if (name.empty()) return std::nullopt;
  return name == "wedged" ? Stopped::Wedged : name == "usb2_too_slow" ? Stopped::Usb2TooSlow : Stopped::Other;
}

RadioStatus::Video video_of(const Json &o) {
  RadioStatus::Video v;
  v.locked = o["locked"].flag();
  v.lock = o["lock"].num();
  v.std = o["std"].str();
  v.video_std = video_std_named(v.std);
  v.rate = o["rate"].num();
  v.colour = o["colour"].flag();
  v.fps = o["fps"].num();
  const std::string aspect = o["aspect"].str();
  if (aspect == "16:9" || aspect == "4:3") v.wide = aspect == "16:9";
  return v;
}

std::optional<RadioStatus::Antennas> antennas_of(const Json &o) {
  const std::string diversity = o["diversity"].str();
  RadioStatus::Antennas a;
  if (diversity == "best") a.diversity = DiversityChoice::Best;
  else if (diversity == "combine") a.diversity = DiversityChoice::Combine;
  else return std::nullopt;  // "off": antenna A alone, an adapter with one path
  a.active = small(o["active"]);
  a.snr_a = o["snr_a"].num();
  a.snr_b = o["snr_b"].num();
  a.snr_c = o["snr_c"].num();
  return a;
}

RadioStatus::Test test_of(const Json &o) {
  RadioStatus::Test t;
  t.done = o["done"].flag();
  t.tuned = o["tuned"].flag();
  t.rate_msps = o["rate_msps"].num();
  t.seconds = o["seconds"].num();
  t.banks = o["banks"].whole();
  t.expected = o["expected"].whole();
  t.lost = o["lost"].whole();
  t.reset_lost = o["reset_lost"].whole();
  t.auto_leaves_s = o["auto_leaves_s"].num(-1);
  t.seq_gaps = o["seq_gaps"].whole();
  t.restarts = o["restarts"].whole();
  t.bad_seconds = small(o["bad_seconds"]);
  t.longest_ms = o["longest_ms"].whole();
  t.stale = o["stale"].whole();
  t.holed = o["holed"].whole();
  t.unwedged = o["unwedged"].whole();
  t.port_resets = o["port_resets"].whole();
  t.app_dropped = o["queue_dropped"].whole() + o["decode_dropped"].whole();
  t.usb_core = small(o["usb_core"], -1);
  t.json = o.text();
  return t;
}

// "<name>_top_ms" and its fellows; none where there is no top (nothing measured).
std::optional<PictureDelay::Ends> ends_of(const Json &o, const std::string &name) {
  const PictureDelay::Ends e{o[name + "_top_ms"].num(), o[name + "_bottom_ms"].num(), o[name + "_slow_ms"].num()};
  return e.top_ms > 0 ? std::optional(e) : std::nullopt;
}
}  // namespace

std::optional<RadioStatus> RadioStatus::parse(const std::string &json) {
  const auto j = Json::parse(json);
  if (!j || !j->is(Json::Kind::Object)) return std::nullopt;
  const Json &s = *j;
  RadioStatus r;
  r.mode = mode_of(s["mode"].str());
  r.open = s["open"].flag(true);
  r.usb3 = s["usb3"].flag();
  r.stopped = stopped_by(s["stopped"].str());
  r.usb2_mb_s = s["usb2_mb_s"].num();
  r.rx_state = s["rx_state"].str();
  r.rx_error = s["rx_error"].str();
  r.last_fault = s["last_fault"].str();
  r.banks = s["banks"].whole(-1);
  r.restarts = s["restarts"].whole();
  r.stream_dropped = s["stream_dropped"].whole();
  r.queue_dropped = s["dropped"].whole();
  r.decode_dropped = s["decode_dropped"].whole();
  r.late_busy = s["late_busy"].whole();
  r.load = std::max(s["dsp_load"].num(), s["decode_load"].num());
  const double demod = s["demod_load"].num();
  r.demod_busiest = demod > 0 && demod >= r.load;

  r.watch_hz = s["watch_hz"].num();
  r.watch_msps = s["watch_msps"].num();
  r.hdzero = s["kind"].str() == "hdzero";
  r.fallback = s["fallback"].flag();
  r.gain_auto = s["gain_auto"].flag();
  r.gain_db = s["gain_db"].num();
  if (s.has("snr_db")) r.snr_db = s["snr_db"].num();
  if (const double mhz = s["carrier_mhz"].num(); mhz > 0) r.carrier_mhz = mhz;
  if (s["video"].is(Json::Kind::Object)) r.video = video_of(s["video"]);
  const Json &hdz = s["hdz"];
  if (!hdz["decoded"].flag(true)) r.undecoded_mode = hdz["mode"].str();
  if (hdz.has("blocks")) r.hdz_blocks = {hdz["blocks"].whole(), hdz["bad_blocks"].whole()};
  r.antennas = antennas_of(s["antennas"]);

  r.scan_step = small(s["scan_step"]);
  r.scan_steps = small(s["scan_steps"]);
  for (const Json &p : s["pilots"].items())
    if (p.is(Json::Kind::Object))
      r.pilots.push_back({{p["mhz"].num(), p["name"].str(), static_cast<float>(p["snr"].num()), p["std"].str(),
                           p["kind"].str() == "hdzero"},
                          p["age_s"].whole()});
  if (s["test"].is(Json::Kind::Object)) r.test = test_of(s["test"]);
  return r;
}

std::optional<PictureDelay> PictureDelay::parse(const std::string &json) {
  const auto j = Json::parse(json);
  if (!j || !j->is(Json::Kind::Object)) return std::nullopt;
  PictureDelay d;
  d.shown = ends_of(*j, "shown");
  d.expected = ends_of(*j, "expected");
  d.queued = ends_of(*j, "queued");
  d.refresh_hz = (*j)["refresh_hz"].num();
  d.front = (*j)["front"].flag();
  return d;
}

}  // namespace kp::desk
