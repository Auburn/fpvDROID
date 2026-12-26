// fpvDROID desktop: the menu's Signal tab: how the adapter receives, which adapter, how the picture gets to the monitor,
// and the figures. The Android app's MenuView.kt (buildSignalPage). Its foot is page_dev.cpp's.
#include <algorithm>
#include <cmath>
#include <utility>

#include "dialogs.h"
#include "pages.h"

namespace kp::desk::pages {

using namespace ui;

namespace {
// The adapters to choose from: any, those that are plugged in, and the one chosen, if that is away.
void adapter_row(Page &p, Context &c) {
  const std::vector<AdapterChoice> &all = c.state.adapters;
  if (all.size() < 2 && c.s.adapter.empty()) return;
  std::vector<AdapterChoice> choices = {{"", tr(Txt::adapter_any)}};
  choices.insert(choices.end(), all.begin(), all.end());
  const auto is_chosen = [&](const AdapterChoice &a) { return a.key == c.s.adapter; };
  if (std::none_of(choices.begin(), choices.end(), is_chosen)) {
    // (of "1:1.4", and of "1:4|2:4" the one at USB 3, which is what its title said while it was there)
    const std::string port = c.s.adapter.substr(c.s.adapter.rfind(':') + 1);
    choices.push_back({c.s.adapter, tr(Txt::adapter_away, {port})});
  }
  const auto now = std::find_if(choices.begin(), choices.end(), is_chosen);
  p.line();
  if (!button(p, tr(Txt::adapter), tr(Txt::adapter_detail), now->title)) return;
  std::vector<std::string> labels;
  for (const AdapterChoice &a : choices) labels.push_back(a.title);
  ask_choice(tr(Txt::adapter), labels, static_cast<int>(now - choices.begin()),
             [choices, was = c.s.adapter, store = &c.store, on = &c.on](int i) {
               const std::string &key = choices[static_cast<size_t>(i)].key;
               if (key == was) return;
               store->update([&](Settings &s) { s.adapter = key; });
               on->pick_adapter();
             });
}

// The way back from the set-up of the adapter, with one plugged in or without: whoever wants their Wi-Fi back may have
// put it away. A Mac needs no set-up.
void give_back_row(Page &p, Context &c) {
#ifdef __APPLE__
  (void)p, (void)c;
#else
  if (!c.state.can_give_back) return;
  p.line();
  if (button(p, tr(Txt::give_back), tr(Txt::give_back_detail), tr(Txt::give_back_button)))
    ask_confirm(tr(Txt::give_back_confirm_title), tr(Txt::give_back_confirm), tr(Txt::give_back_button),
                [on = &c.on] { on->give_adapter_back(); });
#endif
}

// How the picture gets to the monitor. That is not known for some seconds after each change of the window: the row stays
// all the same, as high as the longest of its texts, so that what is under it does not move away from the pointer.
void picture_path_row(Page &p, const Context &c) {
  using Path = WindowInfo::Path;
  Txt now = Txt::picture_path_unknown, detail = Txt::picture_path_unknown_detail;
  if (c.window.path == Path::Direct) {
    now = Txt::picture_path_direct, detail = Txt::picture_path_direct_detail;
  } else if (c.window.path == Path::Composited) {
    now = Txt::picture_path_composited;
    detail = c.window.fullscreen ? Txt::picture_path_full_detail : Txt::picture_path_window_detail;
  }
  float high = 0;
  for (const Txt t : {Txt::picture_path_unknown_detail, Txt::picture_path_direct_detail,
                      Txt::picture_path_full_detail, Txt::picture_path_window_detail})
    high = std::max(high, wrapped_height(tr(t), kDetail, p.width()));
  const std::string title = tr(Txt::a11y_choice, {tr(Txt::picture_path), tr(now)});
  p.line();
  p.row(title, tr(detail), 0, (wrapped_height(title, kTitle, p.width(), 1) + high) / dp_exact(1) + 4);
}
}  // namespace

void SignalPage::draw(Context &c, const Box &at) {
  Page p("signal", at, page_pad(at));
  bool changed = false;
  // Auto has left 40 for 20, or a watch that stays at 40 loses too much: the row says why, and what helps
  const bool fell_back = c.s.sample_rate == RateChoice::Auto && c.state.info && c.state.info->fell_back;
  Txt rate = Txt::sample_rate_detail;
  if (fell_back) rate = Txt::sample_rate_fell_back;
  else if (c.state.info && c.state.info->usb_loses) rate = c.state.info->hdzero ? Txt::usb_loses_hdzero : Txt::usb_loses;
  changed |= choice(p, c, Txt::sample_rate, tr(rate), 216,
                    {tr(Txt::choice_auto), tr(Txt::sample_rate_40), tr(Txt::sample_rate_20)}, &Settings::sample_rate,
                    {tr(Txt::sample_rate_detail), tr(Txt::sample_rate_fell_back), tr(Txt::usb_loses),
                     tr(Txt::usb_loses_hdzero)});
  p.line();
  changed |= choice(p, c, Txt::diversity, tr(Txt::diversity_detail), 184,
                    {tr(Txt::diversity_best), tr(Txt::diversity_combine)}, &Settings::diversity);
  p.line();
  // at 20 MS/s the stream is too narrow to sit beside the channel, and the radio stays centred whatever this says
  changed |= toggle(p, c, Txt::offset_tune, tr(Txt::offset_tune_detail), &Settings::offset_tune,
                    c.s.sample_rate != RateChoice::R20 && !fell_back);
  p.line();
  changed |= toggle(p, c, Txt::blind_spot_repair, tr(Txt::blind_spot_repair_detail), &Settings::blind_spot_repair);
  p.line();
  int manual = !c.s.gain_auto;
  if (p.choice(tr(Txt::gain), tr(Txt::gain_detail), 170, {tr(Txt::choice_auto), tr(Txt::gain_manual)}, &manual)) {
    c.set([&](Settings &s) { s.gain_auto = manual == 0; });
    changed = true;
  }
  if (p.shows("manual gain", !c.s.gain_auto)) {
    p.line();
    float db = c.s.gain_db;
    const Slid slid = p.slider(tr(Txt::manual_gain), tr(Txt::db, {std::lround(db)}),
                               {0, Settings::kGainMax, 30, false, 1, 1}, &db);
    if (slid.changed) {
      if (!_gain_told) _gain_told = c.s.gain_db;
      c.set([&](Settings &s) { s.gain_db = std::round(db); });
    }
    // a new gain interrupts the picture: told once, when the slider is let go, and only if it is a new one
    if (slid.done) tell_gain(c);
  }
  if (changed) {
    _gain_told.reset();  // (the radio is given them all)
    c.on.signal();
  }

  adapter_row(p, c);
  give_back_row(p, c);
  picture_path_row(p, c);
  p.line();
  p.gap(14);
  std::string figures = c.state.stats;
  if (!c.window.display.empty()) {
    if (!figures.empty()) figures += "\n";
    figures += c.window.display;
    if (c.window.refresh_hz > 0) figures += kSep + hz_words(c.window.refresh_hz);
  }
  // Lines of them come and go with the picture: the room they have once taken stays, for the buttons under them
  figures = figures_whole(figures);
  constexpr float kApart = 3;
  const float high = std::round(wrapped_height(figures, kDetail, p.width(), kApart));
  if (_figures_wide != p.width()) _figures_wide = p.width(), _figures_high = 0;
  _figures_high = std::max(_figures_high, high);
  p.words(figures, kDetail, skin::kText2, kApart);
  // The last of them comes by itself, and its room is there from the start, so that nothing under it moves then
  p.gap(kApart);
  const std::string longest = tr(Txt::usb_stopped, {"88.8", "88:88:88"});
  const float stop_high = std::round(wrapped_height(longest, kDetail, p.width(), kApart));
  if (c.state.usb_stop.empty()) p.gap(stop_high / dp_exact(1));
  else p.words(c.state.usb_stop, kDetail, skin::kText2, kApart);
  p.gap((_figures_high - high) / dp_exact(1));
  _dev.draw(c, p);
}

void SignalPage::leave(Context &c) {
  tell_gain(c);
  _figures_high = 0;
}

void SignalPage::tell_gain(Context &c) {
  if (!_gain_told) return;
  const bool another = *_gain_told != c.s.gain_db;
  _gain_told.reset();
  if (another) c.on.signal();
}

}  // namespace kp::desk::pages
