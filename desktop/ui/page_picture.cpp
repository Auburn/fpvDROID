// fpvDROID desktop: the menu's Picture tab: Vsync with the monitor's refresh rate, the picture's adjustments, then what is
// for one kind of video only, in a section each. The Android app's PicturePage.kt; its Max screen Hz is the monitor's own
// setting here.
#include <cmath>

#include "pages.h"

namespace kp::desk::pages {

using namespace ui;

void PicturePage::draw(Context &c, const Box &at) {
  Page p("picture", at, page_pad(at));
  bool changed = false;
  std::string vsync = tr(Txt::vsync_detail);
  if (const float hz = c.window.refresh_hz; hz > 0) {
    constexpr float kSlow = 90;  // 60 and 75 Hz monitors: a faster one shows each strip of the picture sooner
    vsync += "\n" + tr(Txt::screen_hz_now, {hz_words(hz)});
    if (hz < kSlow) vsync += "\n" + tr(Txt::monitor_hz_advice);
  }
  changed |= toggle(p, c, Txt::vsync, vsync, &Settings::vsync);

  const auto section = [&](Txt title, bool *open, const auto &rows) {
    p.line();
    if (!p.section(tr(title), open)) return;
    p.set_in(16);
    rows();
    p.set_in(0);
  };

  // the picture's adjustments: each its value under its words where it is not 0, and a double click puts it back there
  p.line();
  if (p.section(tr(Txt::adjustments), &_adjust)) {
    p.set_in(16);
    const auto adjuster = [&](Txt title, Txt detail, float lo, float PictureAdjust::*what) {
      p.line();
      float v = c.s.adjust.*what;
      const long shown = std::lround(v * 100);
      const std::string words = tr(detail) + (shown == 0 ? "" : "\n" + tr(Txt::adjust_value, {shown}));
      if (!p.slider(tr(title), words, {lo, 1, 0, true, 0.05f}, &v).changed) return;
      c.set([&](Settings &s) { s.adjust.*what = v; });
      changed = true;
    };
    adjuster(Txt::adjust_brightness, Txt::adjust_brightness_detail, -1, &PictureAdjust::brightness);
    adjuster(Txt::adjust_contrast, Txt::adjust_contrast_detail, -1, &PictureAdjust::contrast);
    adjuster(Txt::adjust_saturation, Txt::adjust_saturation_detail, -1, &PictureAdjust::saturation);
    adjuster(Txt::adjust_hue, Txt::adjust_hue_detail, -1, &PictureAdjust::hue);
    adjuster(Txt::adjust_gamma, Txt::adjust_gamma_detail, -1, &PictureAdjust::gamma);
    adjuster(Txt::adjust_sharpness, Txt::adjust_sharpness_detail, 0, &PictureAdjust::sharpness);
    p.line();
    if (p.button(tr(Txt::adjust_reset), tr(Txt::adjust_reset_detail), tr(Txt::adjust_reset_button),
                 !c.s.adjust.neutral())) {
      c.set([](Settings &s) { s.adjust = {}; });
      changed = true;
    }
    p.line();  // (under Reset, which leaves it as it is)
    changed |= toggle(p, c, Txt::adjust_dvr, tr(Txt::adjust_dvr_detail), &Settings::adjust_dvr);
    p.set_in(0);
  }
  const auto row = [&](Txt title, Txt detail, bool Settings::*what) {
    p.line();
    changed |= toggle(p, c, title, tr(detail), what);
  };
  section(Txt::system_analog, &_analog, [&] {
    row(Txt::comb_filter, Txt::comb_filter_detail, &Settings::comb);
    row(Txt::smooth_lines, Txt::smooth_lines_detail, &Settings::smooth_lines);
    p.line();
    changed |= choice(p, c, Txt::hold_torn, tr(Txt::hold_torn_detail), 216,
                      {tr(Txt::choice_off), tr(Txt::hold_torn_1), tr(Txt::hold_torn_2)}, &Settings::hold_frames);
    row(Txt::auto_levels, Txt::auto_levels_detail, &Settings::auto_levels);
    row(Txt::noise_filter, Txt::noise_filter_detail, &Settings::noise_filter);
    row(Txt::weak_signal, Txt::weak_signal_detail, &Settings::weak_signal);
  });
  section(Txt::system_hdzero, &_hdzero, [&] {
    row(Txt::hdzero_osd, Txt::hdzero_osd_detail, &Settings::osd);
    row(Txt::hdzero_hide, Txt::hdzero_hide_detail, &Settings::hdz_hide);
  });
  if (changed) c.on.picture();
}

}  // namespace kp::desk::pages
