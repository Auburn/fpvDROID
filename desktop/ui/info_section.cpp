// fpvDROID desktop: the info section drawn: the watch's figures beside the picture (or in a line under it) while the menu is
// away. Which figures, in what words and colours, and where, is app/info_place.h's. The Android app's InfoLine.kt.
//
// Nothing moves as the figures change: each has a place of its own for as long as the section is up, as large as its widest
// value or as it has been, and one that has no value now leaves its place empty.
#include <algorithm>
#include <cmath>

#include "imgui.h"
#include "pages.h"

namespace kp::desk::pages {

using namespace ui;

namespace {
constexpr float kSide = 12, kFromPicture = 6;     // a column: from the window's edge, and from the picture (dp)
constexpr float kStackGap = 5, kLineGap = 16, kMiddleGap = 28;  // between two figures; between a line's two groups
constexpr float kValueSize = 12.5f, kChannelSize = 22, kSmaller = 0.78f, kUnitDim = 0.7f;

// Words of one size and colour, after one another on a line.
struct Run {
  std::string words;
  Type type;
  Colour colour;
};
using Line = std::vector<Run>;

bool digit(char c) { return c >= '0' && c <= '9'; }
// (each figure as wide as the widest: a number that changes keeps its length)
float digit_width(Type t) {
  float most = 0;
  for (char d = '0'; d <= '9'; d++) most = std::max(most, text_width({&d, 1}, t));
  return most;
}
// Calls draw(x, words) for the pieces of a run from x on, and answers where it ends.
template <class Draw> float each_piece(const Run &r, float x, Draw &&draw) {
  const float wide = digit_width(r.type);
  for (size_t i = 0; i < r.words.size();) {
    size_t n = 1;
    if (digit(r.words[i])) {
      draw(x + (wide - text_width({&r.words[i], 1}, r.type)) / 2, std::string_view(&r.words[i], 1));
      x += wide;
    } else {
      while (i + n < r.words.size() && !digit(r.words[i + n])) n++;
      const std::string_view piece(&r.words[i], n);
      draw(x, piece);
      x += text_width(piece, r.type);
    }
    i += n;
  }
  return x;
}
float width_of(const Line &line) {
  float x = 0;
  for (const Run &r : line) x = each_piece(r, x, [](float, std::string_view) {});
  return std::ceil(x);
}
float height_of(const Line &line) {
  float h = 0;
  for (const Run &r : line) h = std::max(h, line_height(r.type));
  return h;
}

// From x on, in the middle of so many pixels from y down; `over` the picture with a shadow (text_over_picture's).
void draw_line(const Line &line, float x, float y, float high, bool over) {
  float size = 0;
  for (const Run &r : line) size = std::max(size, r.type.size);
  const float base = std::round(y + high / 2 + dp_exact(size) * 0.364f);
  const auto pass = [&](float dx, float dy, Colour shade) {
    float at = x;
    for (const Run &r : line)
      at = each_piece(r, at, [&](float px, std::string_view words) {
        text_at(px + dx, base + dy, words, r.type, shade ? shade : r.colour);
      });
  };
  if (over) {
    const float off = std::max(dp_exact(1), 1.f);
    for (int ring = 1; ring <= 2; ring++)
      for (int dy = -1; dy <= 1; dy++)
        for (int dx = -1; dx <= 1; dx++)
          pass(static_cast<float>(dx * ring) * off, static_cast<float>(dy * ring) * off, skin::rgba(0, 0, 0, 26));
  }
  pass(0, 0, 0);
}

Colour colour_of(const InfoFigure &f) {
  if (f.level == Level::Bad) return skin::kError;
  if (f.level == Level::Low) return skin::kWarn;
  return f.ink == InfoInk::Text ? skin::kText : f.ink == InfoInk::Second ? skin::kText2 : skin::kText3;
}

std::string trimmed(std::string s) {
  while (!s.empty() && s.front() == ' ') s.erase(0, 1);
  while (!s.empty() && s.back() == ' ') s.pop_back();
  return s;
}

// The figure with this value, in at most `room` pixels: on one line, or where that is too narrow on two, its name over its
// number, or its number over its unit.
std::vector<Line> lines_of(const InfoFigure &f, const std::string &value, float size, float room) {
  const Colour c = colour_of(f);
  const bool channel = f.id == InfoFigure::Id::Channel;
  const Type big{(channel ? kChannelSize : kValueSize) * size, channel}, small{kValueSize * kSmaller * size};
  const Run name{f.label, small, c}, number{value, big, c}, unit{f.unit, small, skin::faded(c, kUnitDim)};
  const Line all = {name, number, unit};
  if (width_of(all) <= room) return {all};
  if (!trimmed(f.label).empty()) return {{{trimmed(f.label), small, c}}, {number, unit}};
  if (!trimmed(f.unit).empty()) return {{number}, {{trimmed(f.unit), small, unit.colour}}};
  if (const size_t at = value.find(' '); at != std::string::npos)
    return {{{value.substr(0, at), big, c}}, {{value.substr(at + 1), big, c}}};
  return {all};
}
}  // namespace

float InfoSection::draw(const Context &c, const Box &stage, const InfoPlace &place, float left_from, float right_from) {
  const float scale = dp_exact(1);
  if (!_shown || place != _place || c.s.info_detail != _detail || scale != _scale) {
    _shown = true;
    _place = place;
    _detail = c.s.info_detail;
    _scale = scale;
    _rooms.clear();
  }
  const bool columns = place.kind == InfoPlace::Kind::Columns;
  // a large window's bars have room for larger figures: they are read from further away than the menu is
  const float size =
      columns
          ? std::clamp(std::min(stage.h / dp(680), (std::min(place.left, place.right) - dp(18)) / dp(70)), 1.f, 1.7f)
          : std::clamp(std::min({stage.h / dp(760), stage.w / dp(1100), place.height / dp(30)}), 1.f, 1.35f);
  const std::vector<InfoFigure> all = info_figures(c.state.info ? &*c.state.info : nullptr, c.s.info_detail);

  // each figure's place, no smaller than it has been
  std::vector<std::vector<Line>> lines;
  for (const InfoFigure &f : all) {
    const float bar = f.side == InfoSide::Channel ? place.left : place.right;
    const float room = columns ? bar - dp(kSide + kFromPicture) : 1e9f;
    const auto size_of = [&](const std::vector<Line> &ls) {
      Room r;
      for (const Line &l : ls) r.w = std::max(r.w, std::min(width_of(l), room)), r.h += height_of(l);
      return r;
    };
    Room &r = _rooms[f.id];
    const Room widest = size_of(lines_of(f, f.widest.empty() ? "0" : f.widest, size, room));
    r = {std::max(r.w, f.widest.empty() ? 0 : widest.w), std::max(r.h, widest.h)};
    lines.push_back(f.shown() ? lines_of(f, f.value, size, room) : std::vector<Line>{});
    if (f.shown()) {
      const Room now = size_of(lines.back());
      r = {std::max(r.w, now.w), std::max(r.h, now.h)};
    }
  }
  const auto draw = [&](size_t i, float x, float y, bool end, bool over) {
    for (const Line &l : lines[i]) {
      const float h = height_of(l);
      draw_line(l, end ? x - width_of(l) : x, y, h, over);
      y += h;
    }
  };

  if (!columns) {
    // the channel's figures from the left end, the link's to the right end, what room is over between them
    std::vector<float> widths;
    for (const InfoFigure &f : all) widths.push_back(_rooms[f.id].w);
    const std::vector<bool> in =
        info_room(all, widths, dp(kLineGap), stage.w - 2 * dp(kSide) - dp(kMiddleGap - kLineGap));
    const float cy = stage.bottom() - place.height / 2;
    const Rect picture = layout(stage.rect(), c.s.aspect(), static_cast<Fit>(c.s.fit), c.s.scale);
    const bool over = picture.y + picture.h > cy - place.height / 2 + 1;
    float x = stage.x + dp(kSide), end = stage.right() - dp(kSide);
    for (size_t i = 0; i < all.size(); i++)
      if (all[i].side == InfoSide::Channel && in[i]) {
        draw(i, x, cy - _rooms[all[i].id].h / 2, false, over);
        x += widths[i] + dp(kLineGap);
      }
    for (size_t i = all.size(); i-- > 0;)
      if (all[i].side == InfoSide::Link && in[i]) {
        draw(i, end, cy - _rooms[all[i].id].h / 2, true, over);
        end -= widths[i] + dp(kLineGap);
      }
    return stage.bottom() - place.height;
  }

  // up from the foot of each bar, against the window's edge
  float right_top = stage.bottom() - dp(kSide);
  for (const InfoSide side : {InfoSide::Channel, InfoSide::Link}) {
    const bool end = side == InfoSide::Link;
    std::vector<InfoFigure> figures;
    std::vector<size_t> index;
    std::vector<float> heights;
    for (size_t i = 0; i < all.size(); i++)
      if (all[i].side == side) figures.push_back(all[i]), index.push_back(i), heights.push_back(_rooms[all[i].id].h);
    float bottom = stage.bottom() - dp(kSide);
    const std::vector<bool> in = info_room(figures, heights, dp(kStackGap), bottom - (end ? right_from : left_from));
    for (size_t k = figures.size(); k-- > 0;) {
      if (!in[k]) continue;
      const float top = bottom - heights[k];
      draw(index[k], end ? stage.right() - dp(kSide) : stage.x + dp(kSide), top, end, false);
      if (end) right_top = top;
      bottom = top - dp(kStackGap);
    }
  }
  return right_top;
}

}  // namespace kp::desk::pages
