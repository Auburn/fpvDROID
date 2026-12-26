// The lines put together from several texts (app/status_words.h), word for word. The Android app's StatusWordsTest.
#include "app/status_words.h"

#include "app/text.h"
#include "checks.h"

using namespace kp::desk;

namespace {
RadioStatus status(const std::string &members) {
  const auto st = RadioStatus::parse("{" + members + "}");
  CHECK(st.has_value());
  return st.value_or(RadioStatus{});
}
std::string figures(const std::string &members, const char *delay = nullptr) {
  const auto d = delay ? PictureDelay::parse(std::string("{") + delay + "}") : std::nullopt;
  return figures_words(status(members), d ? &*d : nullptr);
}

void figures_of_the_radio() {
  SAME(figures(""), "USB 2 · processing 0% · 0 dropped · 0 restarts");
  SAME(figures(R"("usb3":true,"watch_msps":40,"gain_auto":true,"gain_db":30,"dsp_load":0.456,"decode_load":0.2,
                  "dropped":1,"stream_dropped":2,"decode_dropped":3,"restarts":1)"),
       "USB 3 · 40 MS/s · gain 30 dB · processing 46% · 6 dropped · 1 restart");
  // by hand the gain is on the slider above; 40 gave way to 20
  SAME(figures(R"("usb3":true,"watch_msps":20,"fallback":true,"gain_db":12,"restarts":12)"),
       "USB 3 · 20 MS/s (40 kept dropping out) · processing 0% · 0 dropped · 12 restarts");
  // ... which it does not for HDZero, nor is it why a USB 2 link is slow
  SAME(figures(R"("usb3":true,"kind":"hdzero","watch_msps":40,"fallback":true)"),
       "USB 3 · 40 MS/s · processing 0% · 0 dropped · 0 restarts");
  SAME(figures(R"("watch_msps":5,"fallback":true)"), "USB 2 · 5 MS/s · processing 0% · 0 dropped · 0 restarts");
}

void figures_of_the_picture_and_the_antennas() {
  const std::string radio = "USB 2 · processing 0% · 0 dropped · 0 restarts";
  const std::string antennas = R"("snr_a":24.4,"snr_b":18.6,"snr_c":26,"active":1)";
  SAME(figures(
           "\"antennas\":{\"diversity\":\"combine\"," + antennas + "}",
           R"("expected_top_ms":8.6,"expected_bottom_ms":7.2,"expected_slow_ms":20.8,"front":true,"refresh_hz":120)"),
       radio + "\nPicture delay 9 ms at the top, 7 at the bottom, drawn straight to the screen"
               " · 5% over 21 ms · 120 Hz display"
               "\nAntenna A 24 dB · B 19 dB · together 26 dB");
  SAME(figures("\"kind\":\"hdzero\",\"antennas\":{\"diversity\":\"combine\"," + antennas + "}"),
       radio + "\nAntenna A 24 dB · B 19 dB · combined");
  SAME(figures("\"antennas\":{\"diversity\":\"best\"," + antennas + "}"),
       radio + "\nAntenna A 24 dB · B 19 dB · using B");
  SAME(figures("\"antennas\":{\"diversity\":\"off\"," + antennas + "}", ""), radio);  // nothing measured, one antenna
  SAME(figures("", R"("queued_top_ms":3,"queued_bottom_ms":4)"),
       radio + "\nPicture delay 3 ms at the top, 4 at the bottom, before the display");
  SAME(figures("", R"("shown_top_ms":3,"shown_bottom_ms":4,"expected_top_ms":9,"front":true)"),
       radio + "\nPicture delay 3 ms at the top, 4 at the bottom");
}

void what_is_watched() {
  SAME(channel_words("R4", 5769, true), "HDZero R4 · 5769 MHz");
  SAME(channel_words("", 5771.6, false), "5772 MHz");
  const auto picture = [](const char *video) {
    return *status(std::string("\"video\":{\"locked\":true,") + video + "}").video;
  };
  SAME(picture_words(picture(R"("std":"NTSC","colour":true,"fps":59.94)"), 27.3, false), "NTSC · 60 fps · 27 dB");
  const auto grey = picture(R"("std":"PAL","colour":false,"fps":50)");
  SAME(picture_words(grey, std::nullopt, false), "PAL · black and white · 50 fps");
  SAME(picture_words(grey, std::nullopt, true), "PAL · black and white (USB 2) · 50 fps");  // the link is why
  // found a moment ago: no rate is said before there is one
  SAME(picture_words(picture(R"("std":"NTSC","colour":true,"fps":0)"), 27.3, false), "NTSC · 27 dB");
  SAME(picture_words(picture(R"("std":"PAL","colour":false,"fps":0.2)"), std::nullopt, false), "PAL · black and white");
}

LinkStatus link(LinkState state, const std::string &message = "", const std::string &cause = "") {
  LinkStatus l;
  l.state = state;
  l.message = message;
  l.cause = cause;
  return l;
}

void how_the_adapter_stands() {
  const auto said = [](const LinkStatus &l) {
    const AppState st = link_words(l);
    return std::to_string(static_cast<int>(st.tone)) + " " + st.headline + " | " + st.detail + " | " +
           st.action.value_or("-") + " | " + st.stats;
  };
  SAME(said({}), "0 No adapter | Plug the Wi-Fi adapter into a USB 3 port. | - | ");
  SAME(said(link(LinkState::NoAdapter, "Another one is there.")), "0 No adapter | Another one is there. | - | ");
  SAME(said(link(LinkState::Opening)), "1 Starting the radio | A few seconds. | - | ");
  SAME(said(link(LinkState::Reopening, "The adapter's USB link froze.")),
       "1 Restarting the radio | The adapter's USB link froze. | - | ");
  SAME(said(link(LinkState::Waiting, "The radio didn't start.", "bring-up: pipe error")),
       "3 Trying again | The radio didn't start. | Try now | The radio didn't start.\nbring-up: pipe error");
  LinkStatus in_use = link(LinkState::Waiting, "Play RX is using the adapter.", "claim failed (adapter busy?)");
  in_use.in_use = true;
  SAME(said(in_use), "3 Adapter in use | Play RX is using the adapter. | Try now | Play RX is using the adapter.\nclaim failed "
                     "(adapter busy?)");
  SAME(said(link(LinkState::Failed, "No.")), "4 Adapter problem | No. | Try again | No.");
  LinkStatus setup = link(LinkState::Setup);
  setup.setup = SetupNeeded::Driver;
  CHECK(link_words(setup).setup == SetupNeeded::Driver && link_words(setup).action == tr(Txt::status_driver_action));
  setup.setup = SetupNeeded::Access;
  CHECK(link_words(setup).headline == tr(Txt::status_access) && link_words(setup).tone == Tone::Warn);
  setup.setting_up = true;
  CHECK(link_words(setup).setting_up && link_words(setup).tone == Tone::Busy && !link_words(setup).action);
  const AppState running = link_words(link(LinkState::Running));
  CHECK(running.headline.empty() && running.quiet());
  // every state but Running has something to say
  for (const LinkState s :
       {LinkState::NoAdapter, LinkState::Setup, LinkState::Switching, LinkState::Opening, LinkState::Reopening})
    CHECK(!link_words(link(s)).headline.empty() && !link_words(link(s)).detail.empty());
}

void what_to_do_when_the_computer_cannot_keep_up() {
  Settings s;
  RadioStatus st;
  st.usb3 = true;
  const std::string rate = " " + tr(Txt::overload_rate_advice);
  const auto is = [&](Txt advice, bool and_the_rate, bool demod_filled = false) {
    const OverloadWords w = overload_words(st, s, demod_filled);
    SAME(w.status, tr(advice));
    SAME(w.signal_tab, tr(advice) + (and_the_rate ? rate : ""));
  };
  is(Txt::overload_advice, true);
  st.watch_msps = 40;
  is(Txt::overload_advice, true);
  st.watch_msps = 20;  // chosen, or Auto's own doing: it is there already
  is(Txt::overload_advice, false);
  st.watch_msps = 40;
  is(Txt::overload_advice_weak_signal, false, true);  // at 20 MS/s that takes as long
  s.weak_signal = false;
  is(Txt::overload_advice, true, true);
  s.diversity = DiversityChoice::Best;
  is(Txt::overload_advice_on_best, true);
  st.usb3 = false;  // it is at 5 MS/s
  is(Txt::overload_advice_on_best, false);
  st.usb3 = st.hdzero = true;
  s.weak_signal = true;
  is(Txt::hdzero_overload_advice_on_best, false, true);
  s.diversity = DiversityChoice::Combine;
  is(Txt::hdzero_overload_advice, false);
  // another program takes up the processor: that is all there is to say, and in one sentence
  for (const bool hdzero : {false, true}) {
    st.hdzero = hdzero;
    const OverloadWords w = overload_words(st, s, true, BusyProgram::Named{"ffmpeg", 62});
    SAME(w.status, "The computer can't keep up: ffmpeg is using 62% of the processor.");
    SAME(w.signal_tab, w.status);
  }
}

void sizes_and_lengths() {
  SAME(size_words(0), "0 kB");
  SAME(size_words(999'499), "999 kB");
  SAME(size_words(1'000'000), "1 MB");
  SAME(size_words(412'499'999), "412 MB");
  SAME(size_words(31'400'000'000), "31.4 GB");
  SAME(length_words(0), "0 s");
  SAME(length_words(59.4), "59 s");
  SAME(length_words(59.5), "1 min 0 s");
  SAME(length_words(552), "9 min 12 s");
  SAME(length_words(3 * 3600 + 5 * 60 + 59), "3 h 5 min");
}
}  // namespace

int main() {
  figures_of_the_radio();
  figures_of_the_picture_and_the_antennas();
  what_is_watched();
  how_the_adapter_stands();
  what_to_do_when_the_computer_cannot_keep_up();
  sizes_and_lengths();
  return done("status_words_tests");
}
