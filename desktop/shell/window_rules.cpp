#include "window_rules.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>

#include "app/text.h"

namespace kp::desk {

// ---- the command line ----

namespace {
// All of `text` as a number over 0; 0: it is none
double positive(const std::string &text) {
  char *end = nullptr;
  const double v = std::strtod(text.c_str(), &end);
  return !text.empty() && end && !*end && v > 0 && v < 1e6 ? v : 0;
}
}  // namespace

Command read_command(const std::vector<std::string> &args) {
  Command c;
  size_t i = 0;
  const auto next = [&] { return i + 1 < args.size() ? args[++i] : std::string(); };
  for (; i < args.size() && c.wrong.empty(); i++) {
    const std::string a = args[i];
    if (a == "--help" || a == "-h") {
      c.help = true;
    } else if (a == "--version") {
      c.version = true;
    } else if (a == "--fullscreen") {
      c.fullscreen = true;
    } else if (a == "--test-card") {
      c.test_card = true;
#if defined(_WIN32)
    } else if (a == "--give-back") {
      c.give_back = true;
#endif
    } else if (a == "--channel") {
      c.channel = next();
      if (!channel_named(c.channel)) c.wrong = tr(Txt::command_no_channel, {c.channel});
    } else if (a == "--quit-after") {
      c.quit_after = positive(next());
      if (c.quit_after <= 0) c.wrong = tr(Txt::command_no_value, {a});
    } else if (a == "--size") {
      char rest = 0;
      if (std::sscanf(next().c_str(), "%dx%d%c", &c.width, &c.height, &rest) != 2 || c.width <= 0 || c.height <= 0 ||
          c.width > 16384 || c.height > 16384)
        c.wrong = tr(Txt::command_no_value, {a});
    } else if (a == "--shot") {
      Command::Shot s;
      s.file = next();
      s.at = positive(next());
      if (s.at <= 0) c.wrong = tr(Txt::command_no_value, {a});
      c.shots.push_back(std::move(s));
    } else {
      c.wrong = tr(Txt::command_unknown, {a});
    }
  }
  return c;
}

// ---- a channel's name, typed ----

bool TypedChannel::typed(char c, double now, std::optional<Channel> &picked) {
  picked.reset();
  c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  if (std::any_of(std::begin(kBands), std::end(kBands), [c](const Band &b) { return b.letter == c; })) {
    _text = c;
  } else if (std::isdigit(static_cast<unsigned char>(c)) && !_text.empty()) {
    picked = channel_named(_text + c);
    if (picked) {
      give_up();
      return true;
    }  // (a 9 is no channel's number: the letter stands, for the right one)
  } else {
    return false;
  }
  _until = now + kGiveUpS;
  return true;
}

bool TypedChannel::give_up() {
  const bool was = !_text.empty();
  _text.clear();
  _until = kNever;
  return was;
}

bool TypedChannel::look(double now) { return now >= _until && give_up(); }

void choose_typed(Settings &s, const Channel &ch) {
  const auto hdzero_has = [&ch](HdzBand b) {
    const std::vector<Channel> &all = channels(b);
    return std::find(all.begin(), all.end(), ch) != all.end();
  };
  choose(s, ch, ch.mhz, s.hdzero && (hdzero_has(HdzBand::Raceband) || hdzero_has(HdzBand::Lowband)));
}

// ---- where the window goes ----

Area window_area(Area was, const std::vector<ScreenArea> &screens, int least_w, int least_h) {
  constexpr int kSeenH = 12, kSeenW = 120;  // so much of the title bar is enough to take hold of it
  was.w = std::max(was.w, least_w), was.h = std::max(was.h, least_h);
  if (screens.empty()) return was;
  const ScreenArea *on = nullptr;
  int most = 0;
  if (was.x != -1 || was.y != -1)
    for (const ScreenArea &screen : screens) {
      const Area &s = screen.free;
      const int across = std::min(was.x + was.w, s.x + s.w) - std::max(was.x, s.x);
      const int down = std::min(was.y, s.y + s.h) - std::max(was.y - screen.title_bar, s.y);
      if (across < std::min(kSeenW, was.w) || down < kSeenH || across <= most) continue;
      most = across;
      on = &screen;
    }
  const auto &[s, bar] = on ? *on : screens[0];
  was.w = std::min(was.w, std::max(s.w, least_w)), was.h = std::min(was.h, std::max(s.h - bar, least_h));
  if (!on) {
    was.x = s.x + std::max(0, (s.w - was.w) / 2);
    was.y = s.y + bar + std::max(0, (s.h - bar - was.h) / 2);
  }
  return was;
}

// ---- how the picture reaches the screen ----

void SettledPath::again(double now) {
  _since = now;
  _said = WindowInfo::Path::Unknown;
}

WindowInfo::Path SettledPath::look(Display::Path path, double now) {
  if (path != _now) _now = path, _since = now;
  if (now - _since >= kSettledS && path != Display::Path::Unknown)
    _said = path == Display::Path::Direct ? WindowInfo::Path::Direct : WindowInfo::Path::Composited;
  return _said;
}

// ---- the title ----

std::string window_title(const Settings &s) {
  std::string title = raw(Txt::app_name);
  if (s.channel_mhz <= 0) return title;
  const auto ch = nearest_channel(s.channel_mhz, s.band, kSameChannelMhz);
  return title + kSep + (s.hdzero ? "HDZero " : "") + (ch ? ch->name() : std::to_string(s.channel_mhz) + " MHz");
}

}  // namespace kp::desk
