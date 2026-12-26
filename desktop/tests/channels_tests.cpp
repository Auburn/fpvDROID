// The channels and what the Spectrum tab makes of them (app/channels.h), and the radio's spectrum (Spectrum::parse).
#include "app/channels.h"

#include <cmath>

#include "checks.h"

using namespace kp::desk;

namespace {
std::string names(const std::vector<Channel> &all) {
  std::string s;
  for (const Channel &c : all) s += (s.empty() ? "" : " ") + c.name();
  return s;
}
std::string named(const std::optional<Channel> &c) { return c ? c->name() : "none"; }

void the_bands() {
  for (const Band &b : kBands) {
    SAME(channels(b.letter).size(), size_t{8});
    for (int i = 0; i < 8; i++) CHECK(channels(b.letter)[static_cast<size_t>(i)].number == i + 1);
  }
  SAME(channels('R')[3].mhz, 5769);
  SAME(channels('E')[4].mhz, 5885);
  SAME(channels('L')[7].mhz, 5621);
  SAME(channels('Q').size(), size_t{0});
  SAME(band_index('F'), 1);
  SAME(named(channel_named("r4")), "R4");
  for (const char *none : {"", "R", "R0", "R9", "Q1", "R44", "4R"}) SAME(named(channel_named(none)), "none");
}

void the_nearest_channel() {
  SAME(named(nearest_channel(5769.9)), "R4");
  SAME(named(nearest_channel(5880)), "R7");       // Raceband first
  SAME(named(nearest_channel(5880, 'F')), "F8");  // the band chosen before that
  SAME(named(nearest_channel(5880, 'A')), "R7");
  SAME(named(nearest_channel(5842, 'F')), "R6");  // (1 MHz off beats F6's 2, whatever the band)
  SAME(named(nearest_channel(5600)), "none");
  SAME(named(nearest_channel(5774.5, 'R', kSameChannelMhz)), "B3");
  SAME(named(nearest_channel(5653, 0, 4)), "none");
  SAME(named(nearest_channel(NAN)), "none");
}

void hdzeros_channels() {
  SAME(names(channels(HdzBand::Raceband)), "R1 R2 R3 R4 R5 R6 R7 R8 E1 F1 F2 F4");
  SAME(names(channels(HdzBand::Lowband)), "L1 L2 L3 L4 L5 L6 L7 L8");
  SAME(named(hdz_channel_at(5880.4, 6)), "R7");  // not F8, which it does not have
  SAME(named(hdz_channel_at(5785, 6)), "none");
  SAME(hdz_band_picked(HdzBand::Raceband, 'F'), 'F');
  SAME(hdz_band_picked(HdzBand::Lowband, 'F'), 'L');
  SAME(hdz_band_picked(HdzBand::Raceband, 'L'), 'R');
  const Plan &p = hdz_plan(HdzBand::Raceband);
  SAME(p.title, "HDZero Raceband");
  for (size_t i = 1; i < p.markers.size(); i++) CHECK(p.markers[i - 1].mhz < p.markers[i].mhz);
  CHECK(p.span == kMainSpan && hdz_plan(HdzBand::Lowband).span == kLowSpan);
}

void what_the_tab_marks() {
  Settings s;
  SAME(plan_of(s).title, "Raceband");
  s.band = 'L';
  CHECK(plan_of(s).span == kLowSpan);
  s.spectrum_system = ChannelSystem::Hdzero;
  SAME(plan_of(s).title, "HDZero Lowband");
  s.spectrum_system = ChannelSystem::Dji;
  SAME(plan_of(s).title, "DJI V1/V2");
  s.dji_model = 2;
  SAME(plan_of(s).title, "DJI O4");
  s.dji_model = 99;
  SAME(plan_of(s).title, "DJI O4");
  SAME(dji_models(), (std::vector<std::string>{"V1/V2", "O3", "O4"}));

  // every channel in its plan's span
  for (const Band &b : kBands)
    for (const Marker &m : analog_plan(b.letter).markers)
      CHECK(m.mhz >= span_of(b.letter).lo && m.mhz <= span_of(b.letter).hi);
}

void where_a_signal_is_put() {
  const Plan race = analog_plan('R');
  SAME(race.spot(5770.5, 12, 'R').name(), "R4");
  SAME(race.spot(5760.5, 12, 'R').name(), "F2");  // on none of the plan's: on the analog channel it would tune
  SAME(race.spot(5719.4, 12, 'R').name(), "5719");
  CHECK(!race.spot(5719.4, 12, 'R').digital());
  // DJI gives one frequency another number in its wide mode
  const Plan &v1 = dji_plan(0);
  SAME(v1.spot(5770, 18, 'R').name(), "CH4");
  SAME(v1.spot(5770, 38, 'R').name(), "CH2 50M");
  CHECK(v1.spot(5770, 18, 'R').digital());
  SAME(v1.spot(5660, 38, 'R').name(), "R1");  // a wide one where there is no wide channel
  Spot dji = v1.spot(5735, 18, 'R');
  dji.kind = SignalKind::Dji;
  SAME(dji.name(), "DJI CH3");
}

void what_picking_one_tunes() {
  const auto picks = [](Settings s, const Spot &spot) -> std::string {
    const Settings was = s;
    if (!pick(s, spot)) return s == was ? "nothing" : "refused, and changed all the same";
    return (s.hdzero ? "HDZero " : "") + std::string(1, s.band) + " " + std::to_string(s.channel_mhz);
  };
  Settings s;
  s.band = 'F';
  SAME(picks(s, analog_plan('R').spot(5768, 12, 'F')), "R 5769");
  SAME(picks(s, analog_plan('R').spot(5719.4, 12, 'F')), "F 5719");  // on none: the frequency, the band as it is
  Spot hdz = analog_plan('R').spot(5881.5, 27, 'F');
  hdz.kind = SignalKind::HdzeroNarrow;
  SAME(picks(s, hdz), "HDZero R 5880");
  hdz.mhz = 5790;
  SAME(picks(s, hdz), "nothing");  // HDZero, but on none of its channels
  SAME(picks(s, dji_plan(1).spot(5768.5, 18, 'F')), "nothing");
  s.spectrum_system = ChannelSystem::Hdzero;
  const Plan &p = hdz_plan(HdzBand::Raceband);
  SAME(picks(s, p.spot(p.markers.front())), "HDZero R 5658");
  SAME(picks(s, p.spot(5820, 12, 'F')), "F 5820");  // an analog signal beside them
  Spot wifi = p.spot(5745, 38, 'F');
  wifi.kind = SignalKind::Wifi;
  SAME(picks(s, wifi), "nothing");
}

void the_radios_spectrum() {
  const auto s = Spectrum::parse(R"({"first_mhz":5635,"bin_mhz":0.5,"at_mhz":5700,"at_width_mhz":30,"sweeps":4,
    "db":[1.5,null,nan,-2],
    "carriers":[{"mhz":5806.2,"width":17.5,"snr":31.5,"kind":"hdzero_narrow"},{"mhz":5769,"width":12,"snr":20},
      {"mhz":null},{"width":3},7],
    "signals":[{"lo_mhz":5735,"hi_mhz":5815,"kind":"wifi","label":"Wi-Fi 149","active":false},
      {"lo_mhz":5490,"hi_mhz":5570,"kind":"wifi"},{"lo_mhz":5700,"hi_mhz":5690,"kind":"dji"},
      {"lo_mhz":5700,"hi_mhz":5720,"kind":"walksnail"},{"lo_mhz":5700,"hi_mhz":5720,"kind":"dji"}]})");
  CHECK(s.has_value());
  if (!s) return;
  SAME(s->first_mhz + s->bin_mhz + s->at_mhz + s->at_width_mhz + s->sweeps, 5635 + 0.5 + 5700 + 30 + 4);
  SAME(s->db.size(), size_t{4});
  CHECK(s->db[0] == 1.5f && std::isnan(s->db[1]) && std::isnan(s->db[2]) && s->db[3] == -2);
  CHECK(!s->empty());
  SAME(s->carriers.size(), size_t{2});
  CHECK(s->carriers[0].kind == SignalKind::HdzeroNarrow && !s->carriers[1].kind);
  SAME(s->signals.size(), size_t{3});  // not the one upside down, nor the one it does not know
  SAME(s->signals[1].label, "Wi-Fi");
  CHECK(!s->signals[0].active && s->signals[1].active);

  std::string where;
  for (const OnAir &a : on_air(*s, analog_plan('R'), 'R')) where += a.spot.name() + "; ";
  SAME(where, "R4; HDZero narrow R5; ");  // left to right
  SAME(wifi_in(*s, kMainSpan).size(), size_t{1});
  SAME(wifi_in(*s, kLowSpan).size(), size_t{1});

  CHECK(Spectrum::parse(R"({"bin_mhz":1,"db":[null,null]})")->empty());
  CHECK(Spectrum::parse(R"({"bin_mhz":1,"db":[]})")->empty());
  for (const char *none : {"", "{}", "[]", R"({"bin_mhz":0,"db":[1]})", R"({"bin_mhz":1})", R"({"bin_mhz":1,"db":[1)"})
    CHECK(!Spectrum::parse(none));
}
}  // namespace

int main() {
  the_bands();
  the_nearest_channel();
  hdzeros_channels();
  what_the_tab_marks();
  where_a_signal_is_put();
  what_picking_one_tunes();
  the_radios_spectrum();
  return done("channels_tests");
}
