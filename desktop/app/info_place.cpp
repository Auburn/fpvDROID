// fpvDROID desktop: the info section, where and what. See info_place.h.
#include "info_place.h"

#include <algorithm>
#include <cmath>
#include <numeric>

#include "text.h"
#include "text_format.h"
#include "watch_figures.h"

namespace kp::desk {

InfoPlace info_place(const Rect &stage, const Rect &picture, float scale) {
  // (rounded down: not a pixel of the section on the picture)
  const float left = std::floor(picture.x - stage.x);
  const float right = std::floor(stage.x + stage.w - (picture.x + picture.w));
  const float foot = std::floor(stage.y + stage.h - (picture.y + picture.h));
  const float column = kInfoColumnLeastDp * scale, line = std::round(kInfoLineDp * scale);
  if (left >= column && right >= column) return {InfoPlace::Kind::Columns, left, right, 0};
  return {InfoPlace::Kind::Line, 0, 0, foot >= kInfoLineLeastDp * scale ? std::min(foot, line) : line};
}

std::string share_words(double share) {
  const double p = share * 100;
  if (p <= 0) return "0";
  if (p < 0.5) return "<1";
  return std::to_string(std::lround(p));
}

std::string offset_words(double mhz) {
  const long tenths = std::lround(mhz * 10);
  const std::string sign = tenths > 0 ? "+" : tenths < 0 ? "\u2212" : "\u00B1";
  return sign + fill_in("%.1f", {static_cast<double>(std::labs(tenths)) / 10});
}

std::vector<InfoFigure> info_figures(const WatchInfo *info, InfoDetail detail) {
  using Id = InfoFigure::Id;
  std::vector<InfoFigure> all;
  if (detail == InfoDetail::None) return all;
  const WatchInfo w = info ? *info : WatchInfo{};
  all.reserve(11);  // (what add() gives out stays where it is)
  const auto add = [&](Id id, InfoSide side, int rank, const char *widest, std::string value) -> InfoFigure & {
    InfoFigure f;
    f.id = id;
    f.side = side;
    f.rank = rank;
    f.widest = widest;
    f.value = std::move(value);
    return all.emplace_back(std::move(f));
  };
  // The words before the number in its text are its label, those after it its unit
  const auto words = [](InfoFigure &f, Txt text) {
    const std::string s = raw(text);
    const std::string place = "%1$s";
    const size_t at = s.find(place);
    if (at == std::string::npos) return;
    f.label = fill_in(s.substr(0, at), {});
    f.unit = fill_in(s.substr(at + place.size()), {});
  };
  const auto whole = [](const std::optional<int> &n) { return n ? std::to_string(*n) : std::string(); };
  const auto db = [](const std::optional<double> &x) { return x ? fill_in("%.0f", {*x}) : std::string(); };

  // the channel's, top down
  const auto channel = InfoSide::Channel, link = InfoSide::Link;
  add(Id::Channel, channel, 0, "W8", w.channel);
  InfoFigure &mhz = add(Id::Mhz, channel, 6, "5888", w.mhz > 0 ? std::to_string(w.mhz) : "");
  words(mhz, Txt::info_mhz);
  mhz.ink = InfoInk::Second;
  InfoFigure &offset = add(Id::Offset, channel, 8, "\u22128.8", w.offset_mhz ? offset_words(*w.offset_mhz) : "");
  if (w.usb2) {  // such a link has no offset to say: its place says why the picture is black and white
    offset.value = tr(Txt::info_usb2);
    offset.level = Level::Bad;
  } else {
    words(offset, Txt::info_mhz);
    if (w.offset_mhz) offset.level = levels::offset(*w.offset_mhz);
  }
  offset.ink = InfoInk::Second;
  add(Id::Format, channel, 11, "", w.format).ink = InfoInk::Second;

  // the link's. On Best, the antenna in use stands out from the one waiting.
  InfoFigure &a = add(Id::AntennaA, link, 1, "88", db(w.snr_a));
  words(a, Txt::info_antenna_a);
  if (w.using_antenna == 1) a.ink = InfoInk::Third;
  if (w.snr_b) {
    InfoFigure &b = add(Id::AntennaB, link, 2, "88", db(w.snr_b));
    words(b, Txt::info_antenna_b);
    if (w.using_antenna == 0) b.ink = InfoInk::Third;
  }
  if (w.hdzero) {
    InfoFigure &f = add(Id::Signal, link, 3, "88", w.corrupt ? share_words(*w.corrupt) : "");
    words(f, Txt::info_corrupt);
    if (w.corrupt) f.level = levels::corrupt(*w.corrupt);
  } else {
    InfoFigure &f = add(Id::Signal, link, 3, "100", whole(w.lock_percent));
    words(f, Txt::info_lock);
    if (w.lock_percent) f.level = levels::lock(*w.lock_percent);
  }
  InfoFigure &usb = add(Id::Usb, link, 5, "100", whole(w.usb_percent));
  words(usb, Txt::info_usb);
  if (w.usb_percent) usb.level = levels::usb(*w.usb_percent);
  if (w.usb_loses) usb.level = std::max(usb.level, Level::Low);  // (from half a percent on, where it goes on)
  InfoFigure &load = add(Id::Load, link, 10, "88", whole(w.load));
  words(load, Txt::info_load);
  if (w.load) load.level = levels::load(*w.load);
  InfoFigure &rate = add(Id::Rate, link, 7, "88", whole(w.rate_msps));
  words(rate, Txt::info_rate);
  if (w.fell_back) rate.level = Level::Low;
  if (w.gain_db) words(add(Id::Gain, link, 12, "88", whole(w.gain_db)), Txt::info_gain);

  if (detail == InfoDetail::Minimal) std::erase_if(all, [](const InfoFigure &f) { return f.rank > kInfoMinimalRank; });
  return all;
}

std::vector<bool> info_room(const std::vector<InfoFigure> &figures, const std::vector<float> &sizes, float gap,
                            float room) {
  std::vector<bool> in(figures.size(), true);
  size_t left = figures.size();
  float all = std::accumulate(sizes.begin(), sizes.end(), 0.f);
  while (left > 0 && all + static_cast<float>(left - 1) * gap > room) {
    size_t out = figures.size();
    for (size_t i = 0; i < figures.size(); i++)
      if (in[i] && (out == figures.size() || figures[i].rank > figures[out].rank)) out = i;
    in[out] = false;
    all -= sizes[out];
    left--;
  }
  return in;
}

}  // namespace kp::desk
