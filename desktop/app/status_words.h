// fpvDROID desktop: what the adapter and the radio are doing, put into the app's words: the lines made of several
// texts. The Android app's StatusWords.kt, and MainActivity's choice of advice.
#pragma once
#include <cstdint>
#include <optional>
#include <string>

#include "busy_program.h"
#include "link_state.h"
#include "ports.h"
#include "radio_status.h"
#include "settings.h"
#include "state.h"

namespace kp::desk {

// The adapter's state, as the status line has it: tone, headline, detail, action and setup are filled in, and in
// trouble stats, where the Signal tab says it again with the radio's own words for what went wrong. Running says
// nothing: what the radio is doing does.
AppState link_words(const LinkStatus &link);

// What came of giving the adapter back to Wi-Fi. plugged_in: there is one, which has its Wi-Fi driver now.
std::string given_back_words(const GivenBack &g, bool plugged_in);

// What is watched: "HDZero R4 · 5769 MHz". name: the channel's ("": on none, by its frequency alone).
std::string channel_words(const std::string &name, double mhz, bool hdzero);

// The picture on screen: "NTSC · black and white · 60 fps · 27 dB". usb2: on a USB 2 link, which is then why.
// The rate is left out until the decoder has one: it counts over a second.
std::string picture_words(const RadioStatus::Video &v, std::optional<double> snr_db, bool usb2);

// The figures at the foot of the Signal tab: the radio's line, the picture's delay where there is a picture, the
// antennas'.
std::string figures_words(const RadioStatus &st, const PictureDelay *delay);

// What a computer that can't keep up with this watch is told. demod_filled: KeepingUp's. other: the program that keeps it
// busy, if there is one: then that is all there is to say. signal_tab: the same there, with what else helps.
struct OverloadWords {
  std::string status, signal_tab;
};
OverloadWords overload_words(const RadioStatus &st, const Settings &s, bool demod_filled,
                             const std::optional<BusyProgram::Named> &other = {});

// "USB data stopped for 0.3 s at 14:02:11". ago_ms: how long ago that is.
std::string usb_stop_words(double ms, int64_t ago_ms);

std::string size_words(int64_t bytes);      // "31.4 GB", "412 MB", "3 kB"
std::string length_words(double seconds);   // "12 s", "9 min 12 s", "1 h 4 min"

}  // namespace kp::desk
