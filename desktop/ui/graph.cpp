// fpvDROID desktop: the Spectrum tab's graph. See graph.h.
#include "graph.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "app/text.h"
#include "imgui.h"
#include "pages.h"

namespace kp::desk::pages {

using namespace ui;

namespace {
constexpr float kBottomDb = -5;
constexpr double kPickCarrierMhz = 10;  // a click this close to a carrier picks it
constexpr int kNameRows = 3, kWifiRows = 3;
constexpr Type kName{12.5f, true}, kNamePlain{12.5f}, kScale{10.5f}, kWifiName{11, true}, kEmpty{13};
constexpr Colour with_alpha(Colour c, int a) { return skin::alpha(c, a); }
// An ELRS tick's narrowest (dp), and how long it takes to fade (s): BandPicture::kElrsTickMs
constexpr float kElrsTickMin = 2, kElrsTickS = 3;
// a Wi-Fi network's colour, or an ELRS link's
Colour colour_of(const AirSignal &n) { return n.kind == SignalKind::Elrs ? skin::kElrs : skin::kWifi; }

// What a box with round corners is `x` pixels from its left edge short of at its top and foot
float corner_at(float x, float width, float radius) {
  const float in = std::min(x, width - x);
  if (in >= radius) return 0;
  const float d = radius - std::max(in, 0.f);
  return radius - std::sqrt(std::max(radius * radius - d * d, 0.f));
}
}  // namespace

std::vector<int> label_rows(const std::vector<std::pair<float, float>> &labels, float gap, int rows) {
  std::vector<float> ends(static_cast<size_t>(rows), -1e9f);
  std::vector<int> out;
  for (const auto &[x, half] : labels) {
    size_t row = 0;
    while (row < ends.size() && x - half < ends[row] + gap) row++;
    if (row == ends.size()) row = static_cast<size_t>(std::min_element(ends.begin(), ends.end()) - ends.begin());
    ends[row] = x + half;
    out.push_back(static_cast<int>(row));
  }
  return out;
}

bool Graph::lit(const Marker &m) const {
  return std::any_of(air.begin(), air.end(), [&](const OnAir &a) { return a.spot.marker == m; });
}

// The plan's channels in the span, but where a wide mode's channel has a narrow one's frequency (DJI V1/V2's 50 Mbps
// channels are on its 25 Mbps CH2, CH4, CH6, CH8) only one of the two, the wide one while it is in use.
std::vector<Marker> Graph::shown() const {
  std::vector<Marker> all, some;
  for (const Marker &m : plan->markers)
    if (m.mhz >= plan->span.lo && m.mhz <= plan->span.hi) all.push_back(m);
  for (const Marker &m : all) {
    const auto twin = std::find_if(all.begin(), all.end(), [&](const Marker &o) {
      return o.wide != m.wide && std::fabs(o.mhz - m.mhz) < 1.0;
    });
    if (twin == all.end() || (m.wide ? lit(m) : !lit(*twin) || lit(m))) some.push_back(m);
  }
  std::stable_sort(some.begin(), some.end(), [](const Marker &a, const Marker &b) { return a.mhz < b.mhz; });
  return some;
}

std::optional<Spot> Graph::draw(const Box &at) const {
  ImDrawList *const l = ImGui::GetWindowDrawList();
  const double lo = plan->span.lo, hi = plan->span.hi;
  const auto x_of = [&](double mhz) { return at.x + static_cast<float>((mhz - lo) / (hi - lo)) * at.w; };
  const auto mhz_at = [&](float x) { return lo + (hi - lo) * static_cast<double>((x - at.x) / at.w); };

  // ---- where the names go: as many rows as they need ----
  std::vector<Name> names;
  std::vector<std::pair<float, float>> spots;
  for (const Marker &m : shown()) {
    const float half = std::ceil(text_width(m.name, kName) / 2);
    const float x = std::clamp(x_of(m.mhz), at.x + half + dp(2), at.right() - half - dp(2));
    names.push_back({m, x, half, 0});
    spots.push_back({x, half + (m.mhz == chosen_mhz ? dp(5) : 0)});
  }
  int rows = 1;
  const std::vector<int> row_of = label_rows(spots, dp(5), kNameRows);
  for (size_t i = 0; i < names.size(); i++) rows = std::max(rows, (names[i].row = row_of[i]) + 1);
  const Box plot{at.x, at.y, at.w, at.h - dp(24 + 16 * static_cast<float>(rows))};
  const float radius = dp(skin::kTileRadius);
  // Between two frequencies, all the way down, but for the round corners
  const auto span = [&](float x0, float x1, Colour c) {
    x0 = std::max(std::round(x0), plot.x);
    x1 = std::min(std::round(x1), plot.right());
    const float from = std::max(x0, plot.x + radius), to = std::min(x1, plot.right() - radius);
    const auto column = [&](float x) {
      const float in = corner_at(x + 0.5f - plot.x, plot.w, radius);
      l->AddRectFilled({x, plot.y + in}, {x + 1, plot.bottom() - in}, c);
    };
    for (float x = x0; x < std::min(x1, plot.x + radius); x++) column(x);
    for (float x = std::max(x0, plot.right() - radius); x < x1; x++) column(x);
    if (to > from) l->AddRectFilled({from, plot.y}, {to, plot.bottom()}, c);
  };
  const auto mark = [&](float x, float width, Colour c) {
    const float w = std::max(dp(width), 1.f), x0 = std::round(x - w / 2);
    if (x0 >= plot.x && x0 + w <= plot.right()) span(x0, x0 + w, c);
  };

  // the scale: at least 30 dB, else the strongest carrier and a little room, in steps of 10
  float peak = 0;
  if (spectrum)
    for (const Carrier &k : spectrum->carriers) peak = std::max(peak, k.snr_db);
  const float top_db = std::clamp(std::ceil((peak + 4) / 10) * 10, 30.f, 60.f), top = plot.y + dp(11);
  const auto y_of = [&](float db) {
    const float t = std::clamp((db - kBottomDb) / (top_db - kBottomDb), 0.f, 1.04f);
    return plot.bottom() - t * (plot.bottom() - top);
  };

  // ---- the pointer: the level under it, and what a click would pick ----
  const Touch t = touch("graph", at, true, false);
  const ImVec2 mouse = ImGui::GetIO().MousePos;
  std::optional<Spot> under;
  if (t.hovered || t.clicked) {
    const double mhz = mhz_at(mouse.x);
    double nearest = kPickCarrierMhz;
    if (mouse.y < plot.bottom())
      for (const OnAir &a : air)
        if (const double off = std::fabs(a.carrier.mhz - mhz); off <= nearest) nearest = off, under = a.spot;
    if (!under && !names.empty()) {
      // (on the names, the one the pointer is on: two rows of them may be close together)
      const auto off = [&](const Name &n) {
        const float dx = std::max(std::fabs(n.x - mouse.x) - n.half, 0.f);
        const float dy = std::fabs(plot.bottom() + dp(13 + 16 * static_cast<float>(n.row)) - mouse.y);
        return mouse.y < plot.bottom() ? static_cast<float>(std::fabs(n.marker.mhz - mhz)) : dx + dy;
      };
      const auto n = std::min_element(names.begin(), names.end(),
                                      [&](const Name &a, const Name &b) { return off(a) < off(b); });
      under = plan->spot(n->marker);
    }
    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
  }
  const auto is_under = [&](const Marker &m) { return under && under->marker == m; };

  // ---- behind the spectrum ----
  fill(plot, skin::kTileRadius, skin::white(10));
  if (sweep_mhz > 0) {
    const float x0 = x_of(sweep_mhz - sweep_width_mhz / 2), x1 = x_of(sweep_mhz + sweep_width_mhz / 2);
    if (x1 > plot.x && x0 < plot.right()) span(x0, x1, skin::white(16));
  }
  // a network in use is tinted, with solid edges; one only heard of (how wide it goes in use is not known yet) fainter,
  // with dashed ones
  std::vector<AirSignal> named = wifi;
  named.insert(named.end(), links.begin(), links.end());
  std::stable_sort(named.begin(), named.end(),
                   [](const AirSignal &a, const AirSignal &b) { return a.lo_mhz < b.lo_mhz; });
  for (const AirSignal &n : named) {
    const float x0 = std::max(plot.x, x_of(n.lo_mhz)), x1 = std::min(plot.right(), x_of(n.hi_mhz));
    span(x0, x1, with_alpha(colour_of(n), n.active ? 30 : 14));
    for (const float x : {std::round(x0), std::round(x1) - 1}) {
      if (x < plot.x + radius || x > plot.right() - radius) continue;
      const Colour c = with_alpha(colour_of(n), n.active ? 130 : 90);
      const float w = std::max(std::floor(dp_exact(1)), 1.f);
      if (n.active) l->AddRectFilled({x, plot.y}, {x + w, plot.bottom()}, c);
      else
        for (float y = plot.y; y < plot.bottom(); y += dp(8))
          l->AddRectFilled({x, y}, {x + w, std::min(y + dp(4), plot.bottom())}, c);
    }
  }
  for (int db = 10; static_cast<float>(db) < top_db; db += 10) {
    const float y = std::round(y_of(static_cast<float>(db)));
    l->AddRectFilled({plot.x, y}, {plot.right(), y + std::max(std::floor(dp_exact(1)), 1.f)}, skin::white(14));
  }
  for (const Name &n : names) {
    const bool chosen = n.marker.mhz == chosen_mhz;
    mark(x_of(n.marker.mhz), 1,
         chosen                ? skin::white(110)
         : is_under(n.marker)  ? skin::white(80)
         : lit(n.marker)       ? with_alpha(skin::kAccent, 90)
                               : skin::white(20));
  }

  // ---- the spectrum: a filled line, broken where nothing has been seen ----
  // The level at each pixel: the highest of the bins on it, or between the two beside it
  std::vector<float> level;
  if (spectrum && !spectrum->empty() && spectrum->bin_mhz > 0) {
    const std::vector<float> &bins = spectrum->db;
    const double step = (hi - lo) / at.w / spectrum->bin_mhz, first = (lo - spectrum->first_mhz) / spectrum->bin_mhz;
    level.assign(static_cast<size_t>(at.w), std::numeric_limits<float>::quiet_NaN());
    const auto bin = [&](long i) {
      return i >= 0 && i < static_cast<long>(bins.size()) ? bins[static_cast<size_t>(i)]
                                                          : std::numeric_limits<float>::quiet_NaN();
    };
    for (size_t x = 0; x < level.size(); x++) {
      const double from = first + static_cast<double>(x) * step, to = from + step;
      const long a = static_cast<long>(std::ceil(from)), b = static_cast<long>(std::ceil(to));
      float v = std::numeric_limits<float>::quiet_NaN();
      for (long i = a; i < b; i++)
        if (const float d = bin(i); !std::isnan(d)) v = std::isnan(v) ? d : std::max(v, d);
      if (a >= b) {
        const float part = static_cast<float>(from - std::floor(from));
        v = bin(a - 1) * (1 - part) + bin(a) * part;  // (NaN if either is)
      }
      level[x] = v;
    }
    const Colour bright = with_alpha(skin::kAccent, 120), dim = with_alpha(skin::kAccent, 10);
    std::vector<ImVec2> line;
    const auto end_line = [&] {
      if (line.size() > 1) l->AddPolyline(line.data(), static_cast<int>(line.size()), skin::kAccent, dp_exact(1.6f));
      line.clear();
    };
    for (size_t i = 0; i < level.size(); i++) {
      if (std::isnan(level[i])) {
        end_line();
        continue;
      }
      const float x = plot.x + static_cast<float>(i), y = y_of(level[i]);
      const float foot = plot.bottom() - corner_at(x + 0.5f - plot.x, plot.w, radius);
      if (y < foot) {
        const Colour c = skin::mix(dim, bright, (plot.bottom() - y) / (plot.bottom() - top));
        l->AddRectFilledMultiColor({x, y}, {x + 1, foot}, c, c, dim, dim);
      }
      line.push_back({x + 0.5f, std::min(y, foot)});
    }
    end_line();
  } else if (!empty.empty()) {
    const std::string all = in_lines(empty, kEmpty, plot.w - 2 * dp(28));
    const float step = line_height(kEmpty) + dp(2);
    float y = plot.cy() - step * static_cast<float>(std::count(all.begin(), all.end(), '\n') + 1) / 2;
    for (size_t from = 0; from <= all.size(); y += step) {
      const size_t to = std::min(all.find('\n', from), all.size());
      text({plot.x, y, plot.w, step}, std::string_view(all).substr(from, to - from), kEmpty, skin::kText2,
           Align::Middle);
      from = to + 1;
    }
  }
  // Each channel an ELRS link was caught on: a tick up from the foot, a channel (1 MHz) wide or kElrsTickMin at least,
  // fading over the seconds the radio keeps it. A link hopping over the whole band shows as a row of them.
  if (spectrum)
    for (const Spectrum::ElrsSeen &e : spectrum->elrs_seen) {
      const float half = std::max(dp(kElrsTickMin) / 2, static_cast<float>(x_of(lo + 1) - x_of(lo)) * 0.4f);
      const float x = x_of(e.mhz);
      if (x - half < plot.x || x + half > plot.right()) continue;
      const float fresh = 1 - std::clamp(e.age_s / kElrsTickS, 0.f, 1.f);
      l->AddRectFilled({std::round(x - half), plot.bottom() - dp(14)}, {std::round(x + half), plot.bottom()},
                       with_alpha(skin::kElrs, static_cast<int>(60 + 180 * fresh)));
    }
  for (int db = 10; static_cast<float>(db) < top_db; db += 10) {  // (over it: a carrier at the edge hides none)
    const std::string words = tr(Txt::db, {db});
    const float base = std::round(y_of(static_cast<float>(db))) - dp(4), w = std::ceil(text_width(words, kScale));
    fill({plot.right() - dp(13) - w, base - dp(10), w + dp(6), dp(13)}, 4, with_alpha(skin::kPanel, 150));
    text_at(plot.right() - dp(10), base, words, kScale, skin::kText2, Align::Right);
  }

  // ---- the networks' names, over it ----
  std::vector<std::pair<float, float>> tags;
  for (const AirSignal &n : named) {
    const float half = std::ceil(text_width(n.label, kWifiName) / 2) + dp(7), least = plot.x + half + dp(4);
    const float mid = (x_of(std::max(n.lo_mhz, lo)) + x_of(std::min(n.hi_mhz, hi))) / 2;
    tags.push_back({std::clamp(mid, least, std::max(least, plot.right() - half - dp(4))), half});
  }
  const std::vector<int> tag_rows = label_rows(tags, dp(4), kWifiRows);
  for (size_t i = 0; i < named.size(); i++) {
    const Box tag{std::round(tags[i].first - tags[i].second), plot.y + dp(6 + 20 * static_cast<float>(tag_rows[i])),
                  2 * tags[i].second, dp(17)};
    fill(tag, tag.h, with_alpha(skin::kPanel, 215));
    text(tag, named[i].label, kWifiName, colour_of(named[i]), Align::Middle);
  }
  outline(plot, skin::kTileRadius, skin::kStroke);

  // ---- under it: the channels, and a frequency every 50 MHz (20 on a narrow span: 2.4 GHz's would have one) ----
  for (const Name &n : names) {
    const bool used = lit(n.marker), chosen = n.marker.mhz == chosen_mhz, picked = is_under(n.marker);
    const float base = plot.bottom() + dp(17 + 16 * static_cast<float>(n.row));
    if (chosen || picked) {
      const Box pill{std::round(n.x - n.half - dp(7)), base - dp(13), 2 * (n.half + dp(7)), dp(17)};
      fill(pill, pill.h, chosen ? skin::white(235) : skin::white(48));
    }
    const Colour c = chosen ? skin::kOnLight : used ? skin::kAccent : picked ? skin::kText : skin::kText3;
    text_at(n.x, base, n.marker.name, used || chosen || picked ? kName : kNamePlain, c, Align::Middle);
  }
  const int every = plan->span.hi - plan->span.lo <= 150 ? 20 : 50;
  for (int mhz = (plan->span.lo + every - 1) / every * every; mhz <= plan->span.hi; mhz += every) {
    const std::string words = std::to_string(mhz);
    const float x = x_of(mhz), half = text_width(words, kScale) / 2;
    if (x - half >= at.x && x + half <= at.right())
      text_at(x, at.bottom() - dp(3), words, kScale, skin::kText3, Align::Middle);
  }

  // ---- the pointer's line and what is there ----
  if (t.hovered && mouse.y < plot.bottom()) {
    mark(mouse.x, 1, skin::white(150));
    const size_t i = static_cast<size_t>(std::clamp(mouse.x - plot.x, 0.f, plot.w - 1));
    const double mhz = mhz_at(mouse.x);
    const bool known = i < level.size() && !std::isnan(level[i]);
    const std::string says = known ? tr(Txt::spectrum_pointer, {mhz, static_cast<double>(level[i])})
                                   : tr(Txt::mhz, {std::lround(mhz)});
    const std::string name = under ? under->name() : "";
    const float name_w = std::ceil(text_width(name, kName)), says_w = std::ceil(text_width(says, kSmall));
    const float w = says_w + (name.empty() ? 0 : name_w + dp(8)) + 2 * dp(10), h = dp(24);
    // beside the pointer, on the side that has the room, and a little over it
    float x = mouse.x + dp(12);
    if (x + w > plot.right() - dp(4)) x = mouse.x - dp(12) - w;
    const Box tag{std::round(std::clamp(x, plot.x + dp(4), std::max(plot.right() - w - dp(4), plot.x + dp(4)))),
                  std::round(std::clamp(mouse.y - h - dp(6), plot.y + dp(4), plot.bottom() - h - dp(4))), w, h};
    fill(tag, 8, skin::rgba(50, 54, 60, 240));
    outline(tag, 8, skin::white(36));
    const Box in = tag.in(dp(10), 0);
    if (!name.empty()) text(in, name, kName, skin::kText);
    text(in, says, kSmall, skin::kText2, Align::Right);
    if (known) dot(plot.x + static_cast<float>(i) + 0.5f, y_of(level[i]), 6, skin::kText);
  }
  return t.clicked ? under : std::nullopt;
}

}  // namespace kp::desk::pages
