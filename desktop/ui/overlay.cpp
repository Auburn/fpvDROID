// fpvDROID desktop: what lies over the picture, or, wherever it leaves any, in the black beside it: the Record button with
// the clip's time; with the menu away also the info section, the status while there is trouble, and, for a moment after the
// pointer has moved there, the way back to the menu and full screen; and a channel's name as it is typed. All but the
// buttons lets the mouse through to the picture.
#include <algorithm>
#include <cmath>
#include <cstdio>

#include "app/text.h"
#include "dialogs.h"
#include "imgui_internal.h"  // the order of the surfaces
#include "pages.h"

namespace kp::desk::pages {

using namespace ui;

namespace {
constexpr double kButtonsS = 3;
constexpr float kDisc = 40, kSide = 12, kLeastBar = 34;
constexpr Type kSays{13}, kSaysHead{13.5f, true}, kTime{12.5f}, kTyped{34, true};

std::string clip_time(double seconds) {
  const long long s = static_cast<long long>(std::max(seconds, 0.));
  char out[32];
  if (s < 3600) std::snprintf(out, sizeof out, "%02lld:%02lld", s / 60, s % 60);
  else std::snprintf(out, sizeof out, "%lld:%02lld:%02lld", s / 3600, s / 60 % 60, s % 60);
  return out;
}

// Lines from (x, y) down; `shade`: with a shadow, over a live picture.
void lines(float x, float y, const std::string &words, Type t, Colour c, bool shade) {
  constexpr float kAny = 1e6f;  // (they are broken already)
  if (shade) {
    const float off = std::max(dp_exact(1), 1.f);
    for (int ring = 1; ring <= 2; ring++)
      for (int dy = -1; dy <= 1; dy++)
        for (int dx = -1; dx <= 1; dx++)
          wrapped(x + static_cast<float>(dx * ring) * off, y + static_cast<float>(dy * ring) * off, kAny, words, t,
                  skin::rgba(0, 0, 0, 30));
  }
  wrapped(x, y, kAny, words, t, c);
}

bool pointer_in(const Box &b) {
  const ImVec2 at = ImGui::GetIO().MousePos;
  return b.has(at.x, at.y);
}
}  // namespace

void Overlay::draw(Context &c, const Status &status, const Box &stage, bool menu_open) {
  if (_moved) _until = now() + kButtonsS;
  _moved = false;
  _up = now() < _until;
  if (_up)
    wake(std::min(_until, now() + 0.5));  // (the pointer may have moved again: that asks for no frame of its own)
  if (stage.w < dp(80) || stage.h < dp(80)) return;

  // the black the picture leaves
  const Rect picture = layout(stage.rect(), c.s.aspect(), static_cast<Fit>(c.s.fit), c.s.scale);
  const float left = std::max(picture.x - stage.x, 0.f), top = std::max(picture.y - stage.y, 0.f);
  const float right = std::max(stage.right() - picture.x - picture.w, 0.f);
  const InfoPlace place = info_place(stage.rect(), picture, dp_exact(1));
  const bool columns = place.kind == InfoPlace::Kind::Columns;

  // the Record button's place, at the top right, held also while there is none: in the bar on the right, in the one above
  // (smaller, to keep to a narrow one), else over the picture; its time under it, or beside it where it is not in a bar on
  // the right
  const bool beside = right >= dp(kLeastBar), above = !beside && top >= dp(kLeastBar);
  const auto within = [](float bar) { return std::min(dp(kDisc), bar - dp(4)); };
  const float disc = beside ? within(right) : above ? within(top) : dp(kDisc);
  Box button{stage.right() - disc - (beside ? std::min(dp(kSide), std::floor((right - disc) / 2)) : dp(kSide)),
             stage.y + (above ? std::min(dp(kSide), std::floor((top - disc) / 2)) : dp(kSide)), disc, disc};
  const float digits = text_width("0", kTime);
  const Box time = beside ? Box{button.cx() - dp(32), button.bottom() + dp(8), dp(64), line_height(kTime)}
                          : Box{button.x - dp(12 + 56), button.y, dp(56), button.h};
  const RecordState &rec = c.state.record;
  using Kind = RecordState::Kind;

  std::optional<Surface> over(std::in_place, "over the picture", stage, true);
  ImGui::BringWindowToDisplayBack(ImGui::GetCurrentWindow());  // (under the buttons, whichever came first)
  if (rec.kind == Kind::Recording) {
    const double ran = std::max(now() - rec.since, 0.);
    const std::string words = clip_time(ran);
    const float w = std::max(text_width(words, kTime), digits * static_cast<float>(words.size() - 1));
    // (from a place of its own on, so that it does not swing as its digits change)
    const float x = beside ? time.cx() - std::ceil(w) / 2 : time.right() - std::ceil(w);
    text_over_picture({x, time.y, time.w, time.h}, words, kTime, skin::kText);
    wake(rec.since + std::floor(ran) + 1);
  }

  // What else is over the picture is for when the menu is away. The two buttons come where the picture leaves room for them,
  // whatever is said there, and that place is kept while they are not up: at the top of the left bar, beside or under each
  // other; in the bar above, before Record; else over the picture's foot, in the middle
  const bool in_left = left >= dp(kLeastBar), row = !in_left && top >= dp(kLeastBar);
  const float b = in_left ? within(left) : row ? within(top) : dp(kDisc);
  const float menu_w = picture_button_width(tr(Txt::menu_button)), row_w = menu_w + dp(8) + b;
  const float before_record = time.x - dp(8);
  Box menu_at{}, full_at{};
  bool word = true;  // MENU, or where the bar is too narrow for it an arrow
  if (in_left) {
    const float room = left - 2 * dp(kSide), y = stage.y + dp(kSide);
    word = room >= dp(72);
    const float w = word ? std::min(menu_w, room) : b,
                x = word ? stage.x + dp(kSide) : stage.x + std::floor((left - b) / 2);
    menu_at = {x, y, w, b};
    full_at = room >= w + dp(8) + b ? Box{x + w + dp(8), y, b, b} : Box{x, y + b + dp(8), b, b};
  } else if (row) {
    menu_at = {before_record - row_w, stage.y + std::min(dp(kSide), std::floor((top - b) / 2)), menu_w, b};
    full_at = {menu_at.right() + dp(8), menu_at.y, b, b};
  } else {
    menu_at = {std::round(stage.cx() - row_w / 2), stage.bottom() - place.height - dp(10) - b, menu_w, b};
    full_at = {menu_at.right() + dp(8), menu_at.y, b, b};
  }

  // the status while there is trouble
  float left_used = full_at.bottom();  // down to where the left bar is taken
  Box act{};
  if (!menu_open && status.say_over_picture()) {
    // In a bar that holds it, under the buttons: a narrower one beside a live picture too, as every line over that one
    // hides some of it (MEASURED: the longest advice takes 11 lines in a bar of 107 dp and 14 in one of 90). Else at the
    // top of the picture, clear of the buttons, on a dark card where that is only the colour bars.
    const bool in_bar = left >= dp(c.state.locked ? 100 : 150);
    const float pad = in_bar ? 0 : dp(14), x = stage.x + (in_left && !in_bar ? left : 0) + dp(kSide) + pad,
                y = in_bar ? left_used + dp(14) : stage.y + dp(kSide + 12);
    const float end = in_bar ? stage.x + left - dp(8)
                             : (beside ? button.x : before_record - (row ? row_w + dp(4) : 0)) - dp(12) - pad;
    const float w = std::min(dp(520), end - x), indent = dp(16);
    const bool two = !status.headline.empty() && !status.detail.empty();
    const std::string head =
        in_lines(status.headline.empty() ? status.detail : status.headline, kSaysHead, w - indent, 4);
    const std::string more = two ? in_lines(status.detail, kSays, w, in_bar ? 12 : 5) : "";
    const float head_h = wrapped_height(head, kSaysHead, w), more_h = two ? dp(5) + wrapped_height(more, kSays, w) : 0;
    const float act_h = status.action.empty() ? 0 : dp(10 + 34), says_h = head_h + more_h + act_h;
    if (!in_bar && !c.state.locked) {
      const float wide = std::max({indent + text_width(head, kSaysHead), text_width(more, kSays),
                                   act_h > 0 ? picture_button_width(status.action) : 0});
      const Box at{x - pad, y - dp(12), std::ceil(std::min(wide, w)) + 2 * pad, says_h + 2 * dp(12)};
      fill(at, 16, skin::rgba(10, 12, 15, 215));
      outline(at, 16, skin::white(46));
    }
    dot(x + dp(4), y + line_height(kSaysHead) / 2, 8, tone_colour(status.tone));
    const bool shade = !in_bar && c.state.locked;
    lines(x + indent, y, head, kSaysHead, skin::kText, shade);
    if (two) lines(x, y + head_h + dp(5), more, kSays, shade ? skin::kText : skin::kText2, shade);
    if (act_h > 0) act = {x, y + says_h - dp(34), std::min(picture_button_width(status.action), w), dp(34)};
    if (in_bar) left_used = y + says_h;
  }

  Box notices = stage;
  if (menu_open) {
    _info.away();
  } else {
    const float right_from = time.bottom() + dp(12);
    const float drawn_from = _info.draw(c, stage, place, left_used + dp(12), right_from);
    // what is said in passing, where the bars have room for it
    if (columns && right >= dp(170) && drawn_from - right_from > dp(140))
      notices = {stage.right() - right, right_from, right, drawn_from - right_from};
    else if (!columns) notices.h -= place.height;
    set_dialog_place(notices);
  }

  // a channel's name as it is typed
  if (!c.window.typed.empty()) {
    const float w = std::ceil(text_width(c.window.typed, kTyped)) + dp(18), wide = w + 2 * dp(18), h = dp(60);
    const float x = columns && left >= wide ? stage.x + (left - wide) / 2 : stage.cx() - wide / 2;
    const float y = columns && left >= wide ? stage.cy() - h / 2 : stage.y + (top >= h ? (top - h) / 2 : dp(16));
    const Box at{std::round(x), std::round(y), wide, h};
    fill(at, 16, skin::rgba(10, 12, 15, 205));
    outline(at, 16, skin::kOnPictureStroke);
    text(at.from(dp(18)), c.window.typed, kTyped, skin::kText);
    fill({at.right() - dp(18 + 14), at.cy() + dp(12), dp(14), dp(3)}, 1, skin::kAccent);  // here comes the number
  }
  over.reset();

  // ---- what can be pressed: each in a surface of its own, no larger than it is with the keyboard's ring ----
  if (rec.kind != Kind::Off) {
    Surface s("record", button.in(-dp(5)));
    const RecordSign sign = rec.kind == Kind::Ready       ? RecordSign::Record
                            : rec.kind == Kind::Recording ? RecordSign::Stop
                                                          : RecordSign::Saving;
    if (record_button("record", button, sign)) c.on.record();
    const Txt what = rec.kind == Kind::Ready       ? Txt::record
                     : rec.kind == Kind::Recording ? Txt::record_stop
                                                   : Txt::record_saving;
    tooltip(rec.kind == Kind::Saving ? tr(what) : hint(what, Txt::shortcut_record_keys));
  }
  if (menu_open) return;
  if (act.w > 0) {
    Surface s("status action", act.in(-dp(5)));
    // (what an adapter's set-up does is said in the menu: that is where it is begun)
    if (picture_button("action", act, status.action)) {
      if (c.state.setup != SetupNeeded::None) on_menu();
      else c.on.status_action();
    }
  }
  if (!_up) return;
  if (pointer_in(menu_at) || pointer_in(full_at)) _until = now() + kButtonsS;
  {
    Surface s("menu button", menu_at.in(-dp(5)));
    const bool pressed = word ? picture_button("menu", menu_at, tr(Txt::menu_button))
                              : icon_button("menu", menu_at, Icon::Right, true);
    tooltip(hint(Txt::menu_show, Txt::shortcut_menu_keys));
    if (pressed) on_menu();
  }
  Surface s("full screen button", full_at.in(-dp(5)));
  if (icon_button("full screen", full_at, c.window.fullscreen ? Icon::Window : Icon::FullScreen, true))
    on_full_screen();
  tooltip(c.window.fullscreen ? hint(Txt::full_screen_leave, Txt::shortcut_back_keys)
                              : hint(Txt::full_screen, kFullScreenKeys));
}

}  // namespace kp::desk::pages
