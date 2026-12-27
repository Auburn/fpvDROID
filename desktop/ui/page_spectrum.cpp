// fpvDROID desktop: the menu's Spectrum tab: whose channels are marked (an analog band, a DJI model, HDZero's band), or
// ELRS at 2.4 GHz, the graph (graph.h), Sweep, and a chip for each thing on the air, each ELRS link and each Wi-Fi
// network. The Android app's SpectrumPage.kt.
// There the tab sweeps from when it is opened; here the picture beside the menu goes on until Sweep is pressed, and what
// the last sweep saw stays up after it.
#include <algorithm>
#include <cmath>

#include "graph.h"
#include "pages.h"

namespace kp::desk::pages {

using namespace ui;

namespace {
constexpr double kDigitalS = 3;  // how long the tab says that a digital channel cannot be watched
}

// Something picked on the tab: tuned as it is named, unless it is digital and no picture is to be had from it.
void SpectrumPage::pick(Context &c, const Spot &spot) {
  bool tuned = false;
  c.set([&](Settings &s) { tuned = kp::desk::pick(s, spot); });
  if (tuned) c.on.tune();
  else _digital_at = now();
}

void SpectrumPage::draw(Context &c, const Box &at, float high) {
  Page p("spectrum", at, page_pad(at));
  const AppState &st = c.state;
  Head head;
  head.systems = {tr(Txt::system_analog), tr(Txt::system_dji), tr(Txt::system_hdzero), tr(Txt::system_elrs)};
  head.system = static_cast<int>(c.s.spectrum_system);
  head.bands = c.s.spectrum_system == ChannelSystem::Dji      ? Head::Bands::Dji
               : c.s.spectrum_system == ChannelSystem::Hdzero ? Head::Bands::Hdzero
               : c.s.spectrum_system == ChannelSystem::Elrs   ? Head::Bands::None
                                                              : Head::Bands::Analog;
  const Span before = plan_of(c.s).span;
  head.draw(p, c.s);
  if (head.system_changed || head.band || head.model) {
    // (the band is the Channel tab's too)
    c.set([&](Settings &s) {
      s.spectrum_system = static_cast<ChannelSystem>(head.system);
      if (head.band) s.band = *head.band;
      if (head.model) s.dji_model = *head.model;
    });
    if (plan_of(c.s).span != before) c.on.spectrum_span();
  }

  const Plan plan = plan_of(c.s);
  if (!st.radio_ready || _last_span != plan.span) _last = {}, _last_span = plan.span;
  const bool live = st.spectrum && !st.spectrum->empty();
  if (live) _last = *st.spectrum;
  Graph g;
  g.plan = &plan;
  if (!_last.empty()) {
    g.spectrum = &_last;
    g.air = on_air(_last, plan, c.s.band);
    g.wifi = wifi_in(_last, plan.span);
    g.links = signals_in(_last, plan.span, SignalKind::Elrs);
  }
  if (st.sweeping && st.spectrum) g.sweep_mhz = st.spectrum->at_mhz, g.sweep_width_mhz = st.spectrum->at_width_mhz;
  // the channel being watched, where the plan has it (one of DJI's is never watched)
  if (plan.analog || (c.s.hdzero && c.s.spectrum_system == ChannelSystem::Hdzero)) g.chosen_mhz = c.s.channel_mhz;
  g.empty = tr(!st.radio_ready                ? Txt::spectrum_no_radio
               : st.sweeping || st.scanning ? Txt::spectrum_sweeping
               : st.locked                  ? Txt::spectrum_hint_picture
                                            : Txt::spectrum_hint);
  p.gap(12);
  // as high as the page has room for with the rest under it
  constexpr float kRest = 330, kLow = 220, kHigh = 360;
  const float graph_h = std::clamp(std::floor(high / dp_exact(1)) - kRest, kLow, kHigh);
  if (const auto picked = g.draw(p.take(graph_h))) pick(c, *picked);

  // Sweep, and what is to be said beside it
  p.gap(12);
  const std::string words = tr(st.sweeping ? Txt::sweep_stop : Txt::sweep);
  const float w = std::max(pill_width(tr(Txt::sweep)), pill_width(tr(Txt::sweep_stop)));
  std::string says;
  const bool busy = std::any_of(g.wifi.begin(), g.wifi.end(), [](const AirSignal &n) { return n.active; });
  if (now() - _digital_at < kDigitalS) {
    says = tr(Txt::spectrum_analog_only);
    wake(_digital_at + kDigitalS);
  } else if (st.radio_ready) {
    // the ELRS finder needs the whole 40 MS/s stream, which USB 2 does not carry: no link would be found
    if (st.usb2 && c.s.spectrum_system == ChannelSystem::Elrs) says = tr(Txt::elrs_needs_usb3);
    else if (st.scanning) says = tr(Txt::spectrum_waiting_scan);
    else if (st.sweeping && (!live || st.spectrum->sweeps == 0) && g.air.empty())
      says = tr(Txt::spectrum_span, {plan.span.lo, plan.span.hi});
    else if (!st.sweeping && g.spectrum) says = tr(Txt::spectrum_last_sweep);
    else if (!g.air.empty() || busy || !g.links.empty()) says = tr(Txt::spectrum_in_use);
    else if (!g.wifi.empty()) says = tr(Txt::spectrum_idle_wifi);
    else if (g.spectrum) says = tr(Txt::spectrum_no_signals);
  }
  const float says_w = p.width() - w - dp(14), says_h = wrapped_height(says, kDetail, says_w);
  const Box row = p.take(std::max(kPillHeight, std::ceil(says_h / dp_exact(1))));
  if (pill("sweep", row.left_part(w).middle(w, dp(kPillHeight)), words, st.radio_ready && (st.sweeping || !st.scanning)))
    c.on.sweep(!st.sweeping);
  wrapped(row.x + w + dp(14), row.cy() - says_h / 2, says_w, says, kDetail, skin::kText2);

  // What is on the air, left to right as in the graph, each named where the graph puts it; then the networks. (A busy
  // network's own carrier is said with the network.)
  bool any = false;
  Flow flow(p, kChipHeight, 8);
  const auto next = [&](float width) {
    if (!any) p.gap(12);
    any = true;
    return flow.next(width);
  };
  int n = 0;
  for (const OnAir &a : g.air) {
    if (a.carrier.kind == SignalKind::Wifi) continue;
    const std::string name = a.spot.name();
    if (chip("air" + std::to_string(n++), next(chip_width(name)), name, std::max(bars_for(a.carrier.snr_db), 1)))
      pick(c, a.spot);
    tooltip(tr(Txt::spectrum_pointer, {a.carrier.mhz, static_cast<double>(a.carrier.snr_db)}));
  }
  // an ELRS link: no picture either
  for (const AirSignal &link : g.links) {
    const std::string note = tr(Txt::elrs_hopping, {std::lround(link.lo_mhz), std::lround(link.hi_mhz)});
    if (chip("elrs" + std::to_string(n++), next(chip_width(link.label, note)), link.label, 0, note,
             skin::alpha(skin::kElrs, 150)))
      _digital_at = now();
    tooltip(tr(Txt::spectrum_span, {std::lround(link.lo_mhz), std::lround(link.hi_mhz)}));
  }
  for (const AirSignal &wifi : g.wifi) {
    const std::string note = tr(wifi.active ? Txt::wifi_in_use : Txt::wifi_idle);
    // there is no picture to be had from a network either
    if (chip("wifi" + std::to_string(n++), next(chip_width(wifi.label, note)), wifi.label, 0, note,
             skin::alpha(skin::kWifi, wifi.active ? 150 : 80)))
      _digital_at = now();
    tooltip(tr(Txt::spectrum_span, {std::lround(wifi.lo_mhz), std::lround(wifi.hi_mhz)}));
  }
}

}  // namespace kp::desk::pages
