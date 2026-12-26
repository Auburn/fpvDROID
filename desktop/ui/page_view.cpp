// fpvDROID desktop: the menu's View tab: how the picture is laid out on its part of the window, and how much is said beside
// it. The Android app's MenuView.kt (buildViewPage), without what only a phone has (goggles, the screen's brightness).
#include <cmath>

#include "pages.h"

namespace kp::desk::pages {

using namespace ui;

void ViewPage::draw(Context &c, const Box &at) {
  Page p("view", at, page_pad(at));
  int wide = c.s.wide;
  if (p.choice(tr(Txt::aspect_ratio), tr(Txt::aspect_ratio_detail), 150, {"4:3", "16:9"}, &wide)) {
    c.set([&](Settings &s) { s.wide = wide == 1; });
    c.on.view();
  }
  p.line();
  static constexpr Txt kFits[] = {Txt::scaling_fit_detail, Txt::scaling_stretch_detail, Txt::scaling_crop_detail};
  if (choice(p, c, Txt::scaling, tr(kFits[c.s.fit >= 0 && c.s.fit < 3 ? c.s.fit : 0]), 216,
             {tr(Txt::scaling_fit), tr(Txt::scaling_stretch), tr(Txt::scaling_crop)}, &Settings::fit))
    c.on.view();
  p.line();
  float scale = c.s.scale;
  if (p.slider(tr(Txt::size), tr(Txt::size_detail, {std::lround(scale * 100)}),
               {Settings::kScaleMin, Settings::kScaleMax, 1, false, 0.05f}, &scale)
          .changed) {
    c.set([&](Settings &s) { s.scale = scale; });
    c.on.view();
  }
  p.line();
  // (the section is away while the menu is open: it comes with its figures as the menu closes)
  choice(p, c, Txt::info_detail, tr(Txt::info_detail_detail), 240,
         {tr(Txt::info_detail_none), tr(Txt::info_detail_minimal), tr(Txt::info_detail_full)}, &Settings::info_detail);
  tooltip(hint(Txt::shortcut_info, Txt::shortcut_info_keys));
}

}  // namespace kp::desk::pages
