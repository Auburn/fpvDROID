// fpvDROID desktop: the status in words. See status_words.h.
#include "status_words.h"

#include <chrono>
#include <cmath>
#include <ctime>
#include <initializer_list>

#include "text.h"
#include "text_format.h"

namespace kp::desk {

namespace {
// Those of the parts that say something, `between` them.
std::string joined(std::initializer_list<std::string> parts, const char *between = kSep) {
  std::string s;
  for (const std::string &p : parts)
    if (!p.empty()) s += (s.empty() ? "" : between) + p;
  return s;
}

AppState said(Tone tone, Txt headline, std::string detail, std::optional<Txt> action = std::nullopt) {
  AppState st;
  st.tone = tone;
  st.headline = tr(headline);
  st.detail = std::move(detail);
  if (action) st.action = tr(*action);
  return st;
}

// Both antennas and what is made of the two.
std::string antennas_words(const RadioStatus::Antennas &a, bool hdzero) {
  // (HDZero combines carrier by carrier, in its decoder: there is no figure for the two together)
  const std::string use = a.diversity == DiversityChoice::Combine
                              ? (hdzero ? tr(Txt::stats_combined) : tr(Txt::stats_together, {a.snr_c}))
                              : tr(a.active == 1 ? Txt::stats_using_b : Txt::stats_using_a);
  return joined({tr(Txt::stats_antennas, {a.snr_a, a.snr_b}), use});
}

// How old the picture is on screen, as far along as the display lets it be measured; "": nothing measured.
std::string delay_words(const PictureDelay &d) {
  const auto &ends = d.shown ? d.shown : d.expected ? d.expected : d.queued;
  if (!ends) return "";
  const Txt words = d.shown      ? Txt::picture_delay
                    : d.expected ? (d.front ? Txt::picture_delay_front : Txt::picture_delay)
                                 : Txt::picture_delay_queued;
  return joined({tr(words, {ends->top_ms, ends->bottom_ms}),
                 ends->slow_ms > 0 ? tr(Txt::picture_delay_slow, {ends->slow_ms}) : "",
                 d.refresh_hz > 0 ? tr(Txt::picture_delay_display, {d.refresh_hz}) : ""});
}
}  // namespace

std::string given_back_words(const GivenBack &g, bool plugged_in) {
  if (!g.failed.empty()) return tr(Txt::give_back_failed, {g.failed});
  if (g.restart) return tr(Txt::give_back_restart);
  if (!plugged_in) return tr(g.others ? Txt::give_back_others_away : Txt::give_back_done_away);
  return joined({tr(Txt::give_back_done), g.others ? tr(Txt::give_back_others) : ""}, ". ");
}

AppState link_words(const LinkStatus &link) {
  const auto detail = [&](Txt usual) { return link.message.empty() ? tr(usual) : link.message; };
  AppState st;
  switch (link.state) {
    case LinkState::Running: return st;
    case LinkState::NoAdapter:
      return said(Tone::Idle, Txt::status_no_adapter, detail(Txt::status_no_adapter_detail));
    case LinkState::Switching: return said(Tone::Busy, Txt::status_switching, tr(Txt::status_switching_detail));
    case LinkState::Opening: return said(Tone::Busy, Txt::status_opening, detail(Txt::status_opening_detail));
    case LinkState::Reopening: return said(Tone::Busy, Txt::status_reopening, detail(Txt::status_reopening_detail));
    case LinkState::Setup:
      if (link.setting_up) {
        st = said(Tone::Busy, Txt::status_setting_up, tr(Txt::status_setting_up_detail));
      } else if (link.setup == SetupNeeded::Access) {
        st = said(Tone::Warn, Txt::status_access, detail(Txt::status_access_detail), Txt::status_access_action);
      } else {
        st = said(Tone::Warn, Txt::status_driver, detail(Txt::status_driver_detail), Txt::status_driver_action);
      }
      st.setup = link.setup;
      st.setting_up = link.setting_up;
      break;
    case LinkState::Waiting:
      st = said(Tone::Warn, link.in_use ? Txt::status_in_use : Txt::status_waiting, link.message, Txt::status_waiting_action);
      break;
    case LinkState::Failed: st = said(Tone::Error, Txt::status_failed, link.message, Txt::status_try_again); break;
  }
  // (the status line keeps to plain words, and a narrow window may cut even those short)
  if (st.tone == Tone::Warn || st.tone == Tone::Error) st.stats = joined({st.detail, link.cause}, "\n");
  return st;
}

std::string channel_words(const std::string &name, double mhz, bool hdzero) {
  return (hdzero ? tr(Txt::system_hdzero) + " " : "") + joined({name, tr(Txt::mhz, {std::lround(mhz)})});
}

std::string picture_words(const RadioStatus::Video &v, std::optional<double> snr_db, bool usb2) {
  return joined({v.std, v.colour ? "" : tr(usb2 ? Txt::status_black_and_white_usb2 : Txt::status_black_and_white),
                 v.fps >= 0.5 ? tr(Txt::status_fps, {v.fps}) : "",  // (none yet, in a picture's first second)
                 snr_db ? tr(Txt::status_db, {*snr_db}) : ""});
}

std::string figures_words(const RadioStatus &st, const PictureDelay *delay) {
  const bool streaming = st.watch_msps > 0;
  const std::string usb = joined({tr(st.usb3 ? Txt::stats_usb3 : Txt::stats_usb2),
                                  streaming ? tr(Txt::stats_rate, {st.watch_msps}) : ""});
  const std::string radio = joined({st.fell_back() ? usb + " " + tr(Txt::stats_fallback) : usb,
                                    streaming && st.gain_auto ? tr(Txt::stats_gain, {st.gain_db}) : "",
                                    tr(Txt::stats_processing, {st.load * 100}),
                                    tr(Txt::stats_dropped, {st.stream_dropped + st.queue_dropped + st.decode_dropped}),
                                    tr(Plural::stats_restarts, st.restarts, {st.restarts})});
  return joined({radio, delay ? delay_words(*delay) : "", st.antennas ? antennas_words(*st.antennas, st.hdzero) : ""},
                "\n");
}

OverloadWords overload_words(const RadioStatus &st, const Settings &s, bool demod_filled,
                             const std::optional<BusyProgram::Named> &other) {
  if (other) {
    const std::string words = tr(Txt::overload_by, {other->program, other->percent});
    return {words, words};
  }
  // The fullest thread is the one Weak signal recovery works on: no other switch makes that one's work less.
  const bool weak_signal_fills = !st.hdzero && demod_filled && s.weak_signal;
  // Diversity to Best only from Combine (on Best, HDZero has nothing left to suggest)
  const bool combine = s.diversity == DiversityChoice::Combine;
  const Txt advice = weak_signal_fills ? Txt::overload_advice_weak_signal
                     : st.hdzero       ? (combine ? Txt::hdzero_overload_advice : Txt::hdzero_overload_advice_on_best)
                                       : (combine ? Txt::overload_advice : Txt::overload_advice_on_best);
  // (HDZero is at 40 MS/s whatever, USB 2 at 5, this watch may be at 20 already, and Weak signal recovery takes as long
  // there)
  const bool rate_helps = !st.hdzero && st.usb3 && st.watch_msps != 20 && !weak_signal_fills;
  return {tr(advice), rate_helps ? tr(advice) + " " + tr(Txt::overload_rate_advice) : tr(advice)};
}

std::string usb_stop_words(double ms, int64_t ago_ms) {
  const auto at = std::chrono::system_clock::now() - std::chrono::milliseconds(ago_ms);
  const std::time_t s = std::chrono::system_clock::to_time_t(at);
  std::tm t{};
#ifdef _WIN32
  localtime_s(&t, &s);
#else
  localtime_r(&s, &t);
#endif
  return tr(Txt::usb_stopped, {fill_in(ms < 95 ? "%.2f" : "%.1f", {ms / 1000}),
                               fill_in("%02d:%02d:%02d", {t.tm_hour, t.tm_min, t.tm_sec})});
}

std::string size_words(int64_t bytes) {
  if (bytes >= 1'000'000'000) return tr(Txt::size_gb, {static_cast<double>(bytes) / 1e9});
  if (bytes >= 1'000'000) return tr(Txt::size_mb, {static_cast<long long>((bytes + 500'000) / 1'000'000)});
  return tr(Txt::size_kb, {static_cast<long long>((bytes + 500) / 1000)});
}

std::string length_words(double seconds) {
  const long long s = std::llround(seconds);
  if (s < 60) return tr(Txt::length_s, {s});
  if (s < 3600) return tr(Txt::length_min_s, {s / 60, s % 60});
  return tr(Txt::length_h_min, {s / 3600, s % 3600 / 60});
}

}  // namespace kp::desk
