// fpvDROID desktop: what the menu's pages have in common. See pages.h.
#include "pages.h"

#include <algorithm>
#include <cmath>

#include "imgui.h"

namespace kp::desk::pages {

using namespace ui;

bool toggle(Page &p, Context &c, Txt title, const std::string &detail, bool Settings::*what, bool enabled) {
  bool on = c.s.*what;
  if (!p.toggle(tr(title), detail, &on, enabled)) return false;
  c.set([&](Settings &s) { s.*what = on; });
  return true;
}

float words_room(const Page &p, float control) {
  const float beside = p.width() - control - dp(20);
  return control > dp(100) && beside < dp(160) ? p.width() : beside;
}

bool button(Page &p, const std::string &title, const std::string &detail, const std::string &words, bool enabled,
            const Says &others) {
  float control = pill_width(words), high = 0;
  for (const std::string &w : others.words) control = std::max(control, pill_width(w));
  const float room = words_room(p, control);
  for (const std::string &d : others.details)
    high = std::max(high, wrapped_height(in_lines(d, kDetail, room - 1), kDetail, room));
  const bool pressed = p.button(title, in_lines(detail, kDetail, room - 1), words, enabled, control, high);
  if (pill_width(words) > p.width()) tooltip(words);
  return pressed;
}

bool button_at_foot(Page &p, float whole, const std::string &title, const std::string &detail,
                    const std::string &words) {
  // (broken into lines here, as button() will: a line it is given fits, and is left as it is)
  const std::string lines = in_lines(detail, kDetail, words_room(p, pill_width(words)) - 1);
  p.to_foot(p.button_height(title, lines, words), whole);
  p.line();
  return button(p, title, lines, words);
}

std::string hint(const std::string &what, Txt keys) {
#ifdef __APPLE__
  const char *held = raw(Txt::key_cmd);
#else
  const char *held = raw(Txt::key_ctrl);
#endif
  return what + "\n" + tr(keys, {held});
}
std::string hint(Txt what, Txt keys) { return hint(tr(what), keys); }

std::string hz_words(float hz) {
  const float whole = std::round(hz);
  return std::fabs(hz - whole) < 0.01f ? tr(Txt::hz, {static_cast<int>(whole)}) : tr(Txt::hz_fraction, {hz});
}

float page_pad(const Box &card) { return card.w < dp(340) ? 16 : 20; }

// ------------------------------------------------------------------------------------------------ the status
Status status_of(const AppState &state, const WindowInfo &window) {
  if (!window.trouble.empty())
    return {Tone::Error, tr(Txt::status_display), tr(Txt::status_display_detail, {window.trouble}), ""};
  return {state.tone, state.headline, state.detail, state.action.value_or("")};
}

skin::Colour tone_colour(Tone t) {
  switch (t) {
    case Tone::Live: return skin::kAccent;
    case Tone::Busy: return skin::white(255);
    case Tone::Warn: return skin::kWarn;
    case Tone::Error: return skin::kError;
    case Tone::Idle: break;
  }
  return skin::kText3;
}

std::string in_lines(const std::string &words, Type t, float width, int most, bool *cut) {
  std::string out, line;
  int lines = 1;
  bool over = false;
  const auto fits = [&](const std::string &s) { return text_width(s, t) <= width; };
  const auto end_line = [&] {
    if (most > 0 && lines == most) {
      over = true;
      return;
    }
    out += line + "\n";
    line.clear();
    lines++;
  };
  size_t at = 0;
  while (at < words.size() && !over) {
    size_t end = words.find_first_of(" \n", at);
    if (end == std::string::npos) end = words.size();
    std::string word = words.substr(at, end - at);
    if (!line.empty() && !fits(line + " " + word)) end_line();
    if (over) break;
    if (!line.empty()) line += " ";
    while (
        !fits(line + word)) {  // a word longer than a line: as much of it as goes on one, up to a slash if it has any
      size_t n = 0, slash = 0;
      while (n < word.size()) {
        size_t next = n + 1;
        while (next < word.size() && (static_cast<unsigned char>(word[next]) & 0xc0) == 0x80) next++;
        if (n > 0 && !fits(line + word.substr(0, next))) break;
        n = next;
        if (word[n - 1] == '/' || word[n - 1] == '\\') slash = n;
      }
      if (slash > 0 && n < word.size()) n = slash;
      if (n >= word.size()) break;
      line += word.substr(0, n);
      word.erase(0, n);
      end_line();
      if (over) break;
    }
    if (over) break;
    line += word;
    if (end < words.size() && words[end] == '\n') end_line();
    at = end + 1;
  }
  if (cut) *cut = over;
  if (over) {
    while (!line.empty() && !fits(line + "\u2026")) {
      const size_t space = line.rfind(' ');
      line.resize(space == std::string::npos ? 0 : space);
    }
    line += "\u2026";
  }
  return out + line;
}

std::string figures_whole(const std::string &words) {
  constexpr size_t kLongest = 40;  // (a sentence is no figure)
  constexpr const char *kStays = "\u00A0";
  std::string out;
  for (size_t at = 0; at < words.size();) {
    const size_t line_end = std::min(words.find('\n', at), words.size());
    const std::string line = words.substr(at, line_end - at);
    const size_t apart = std::string_view(kSep).size();
    for (size_t from = 0; from <= line.size();) {
      size_t to = line.find(kSep, from);
      const bool last = to == std::string::npos;
      if (last) to = line.size();
      const std::string part = line.substr(from, to - from);
      for (const char c : part)
        if (c == ' ' && part.size() <= kLongest && line.find(kSep) != std::string::npos) out += kStays;
        else out += c;
      if (!last) out += kStays + std::string(kSep).substr(1);  // (the dot stays at the line's end)
      from = to + apart;
      if (last) break;
    }
    if (line_end < words.size()) out += '\n';
    at = line_end + 1;
  }
  return out;
}

// ------------------------------------------------------------------------------------------------ the rail's tabs
namespace {
// The tab's sign, 24 dp across about (x, y): lines, as thick as the letters under it.
void tab_sign(Tab t, float x, float y, Colour c) {
  ImDrawList *const l = ImGui::GetWindowDrawList();
  const float u = dp_exact(1), wide = dp_exact(1.6f);
  const auto at = [&](float dx, float dy) { return ImVec2(x + dx * u, y + dy * u); };
  const auto line = [&](std::initializer_list<ImVec2> points) {
    for (const ImVec2 &p : points) l->PathLineTo(p);
    l->PathStroke(c, wide);
  };
  const auto frame = [&](float x0, float y0, float x1, float y1, float radius) {
    l->AddRect(at(x0, y0), at(x1, y1), c, radius * u, wide);
  };
  switch (t) {
    case Tab::Channel:  // a television with its two rods
      frame(-9.5f, -4, 9.5f, 9, 3);
      line({at(-4.5f, -9), at(0, -4.4f), at(4.5f, -9)});
      break;
    case Tab::Spectrum:  // a low hill and a high one
      line({at(-10, 7.5f), at(-7, 7.5f), at(-5, 0), at(-3, 7.5f), at(0, 7.5f), at(3.2f, -8), at(6.4f, 7.5f),
            at(10, 7.5f)});
      break;
    case Tab::View:  // an eye
      l->PathLineTo(at(-10, 0));
      l->PathBezierCubicCurveTo(at(-5.5f, -8.6f), at(5.5f, -8.6f), at(10, 0));
      l->PathBezierCubicCurveTo(at(5.5f, 8.6f), at(-5.5f, 8.6f), at(-10, 0));
      l->PathStroke(c, wide, ImDrawFlags_Closed);
      l->AddCircle(at(0, 0), 2.9f * u, c, 0, wide);
      break;
    case Tab::Picture:  // a photograph: hills, and the sun
      frame(-9.5f, -8, 9.5f, 8, 3);
      line({at(-8.8f, 5), at(-3.6f, -0.6f), at(0.6f, 3.6f), at(3.4f, 0.8f), at(8.8f, 5.6f)});
      l->AddCircleFilled(at(4.4f, -3.6f), 1.7f * u, c);
      break;
    case Tab::Signal:  // the bars the channels have theirs in
      for (int i = 0; i < 4; i++) {
        const float bx = -8.4f + static_cast<float>(i) * 5.6f;
        line({at(bx, 8), at(bx, 3.6f - static_cast<float>(i) * 3.8f)});
      }
      break;
    case Tab::Dvr:  // the Record button
      l->AddCircle(at(0, 0), 9 * u, c, 0, wide);
      l->AddCircleFilled(at(0, 0), 4.2f * u, c);
      break;
  }
}
}  // namespace

bool tab_button(Tab which, const Box &at, bool chosen) {
  static constexpr Txt kNames[kTabs] = {Txt::tab_channel, Txt::tab_spectrum, Txt::tab_view,
                                        Txt::tab_picture, Txt::tab_signal,   Txt::tab_dvr};
  const std::string name = tr(kNames[static_cast<int>(which)]);
  const Touch t = touch(raw(kNames[static_cast<int>(which)]), at);
  if (chosen) fill(at, skin::kTabRadius, skin::kFillStrong);
  else if (t.hovered || t.pressed) fill(at, skin::kTabRadius, skin::white(t.pressed ? 28 : 14));
  const Colour c = chosen || t.hovered ? skin::kText : skin::kText2;
  const Type type{skin::kSmallSize, chosen};
  if (at.h >= dp(46)) {  // else the window is too low for both: the words alone
    tab_sign(which, std::round(at.cx()), std::round(at.y + at.h * 0.37f), chosen ? skin::kAccent : c);
    text({at.x, at.bottom() - dp(22), at.w, dp(16)}, name, type, c, Align::Middle);
  } else {
    text(at, name, type, c, Align::Middle);
  }
  if (t.focused) focus_ring(at.in(dp(3)), skin::kTabRadius - 3);
  return t.clicked;
}

}  // namespace kp::desk::pages
