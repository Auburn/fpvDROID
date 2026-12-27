// fpvDROID desktop: the info section beside the picture while the menu is away: where there is room for it, and which
// figures it has, in what words, order and colour. As data: ui/ draws it. The Android app's InfoPlace.kt, and
// InfoLine.kt but for its drawing.
#pragma once
#include <string>
#include <vector>

#include "display/layout.h"
#include "settings.h"
#include "state.h"

namespace kp::desk {

// ---- where ----
// On the window's black beside the picture, wherever the bars it leaves are large enough; over the picture's foot only
// where there are none. (A phone's third place, all of it in one bar, is for a camera's cutout that takes the other:
// the picture stands in the middle of a window, and its bars are alike.)
struct InfoPlace {
  enum class Kind {
    // Both bars beside the picture: the channel's figures up from the foot of the left one, the link's up from the foot
    // of the right one, against the window's edge.
    Columns,
    // A line along the foot of the window, `height` high: the channel's figures from the left, the link's to the right;
    // in the bar under the picture, or over the picture's foot where no bar holds it.
    Line,
  } kind = Kind::Line;
  float left = 0, right = 0;  // Columns: the bars' widths
  float height = 0;
  bool operator==(const InfoPlace &) const = default;
};
// In dp: a line, and the least of a bar that takes one; the least width of a bar that takes a column.
inline constexpr float kInfoLineDp = 56, kInfoLineLeastDp = 24, kInfoColumnLeastDp = 60;

// stage: what the picture is laid out in, and `picture` where it lies (display/layout.h), px; scale: px a dp.
InfoPlace info_place(const Rect &stage, const Rect &picture, float scale);

// ---- what ----
enum class InfoSide { Channel, Link };
// How strongly a figure is drawn while its level is Ok: as text, dimmer (Second), or as something not in use (Third).
enum class InfoInk { Text, Second, Third };

struct InfoFigure {
  enum class Id { Channel, Mhz, Offset, Format, AntennaA, AntennaB, Signal, Usb, Load, Rate, Gain } id = Id::Channel;
  InfoSide side = InfoSide::Channel;
  // The highest gives way first where there is no room for all; the lowest, up to kInfoMinimalRank, are Minimal's.
  int rank = 0;
  // Label and unit are drawn smaller than the value, the unit dimmer too: "Lock " "98" "%". value "": there is none to
  // give now, and the figure's place is left empty, so that the others stay where they are.
  std::string label, value, unit;
  // The widest value it mostly has: the place it is given from the start ("": none known, as wide as it has been).
  std::string widest;
  Level level = Level::Ok;
  InfoInk ink = InfoInk::Text;
  bool shown() const { return !value.empty(); }
};
inline constexpr int kInfoMinimalRank = 4;

// The figures of `info` (null: no watch) as much as `detail` asks for, in their order: the channel's, then the link's.
// Always the same ones for one watch: a figure without a value holds its place. Those a watch may never have (the
// second antenna, the gain while it is set by hand) are in only with one.
std::vector<InfoFigure> info_figures(const WatchInfo *info, InfoDetail detail);

// Which of figures have room, where each takes sizes[i] (its height in a column, its width in a line) with `gap`
// between two: the highest ranks give way first. One bool each.
std::vector<bool> info_room(const std::vector<InfoFigure> &figures, const std::vector<float> &sizes, float gap,
                            float room);

std::string share_words(double share);  // 0..1 as a whole percentage, no sign: "12"; "<1" for some, "0" for none
std::string offset_words(double mhz);   // to a tenth, with its sign: "+1.3", "−0.4" (a minus sign), "±0.0"

}  // namespace kp::desk
