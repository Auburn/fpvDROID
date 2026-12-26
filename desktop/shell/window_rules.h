// fpvDROID desktop: what the window goes by, without the window (app_window.cpp has that), so that it can be tested: the
// command line, a channel's name being typed, where the window goes on the screens there are now, and when to believe
// what the display says of the picture's path.
#pragma once
#include <optional>
#include <string>
#include <vector>

#include "app/channels.h"
#include "app/settings.h"
#include "display/display.h"
#include "ui/menu.h"

namespace kp::desk {

// ---- the command line ----
struct Command {
  bool help = false, version = false;
  bool fullscreen = false;   // from the start, whatever it was when it was last closed
  bool test_card = false;    // a moving test picture in place of video
  std::string channel;       // to watch from the start: "R4"
  bool give_back = false;    // no window: the adapter given back to Wi-Fi (shell/give_back.h; Windows, not in --help)
  // for tests (not in --help)
  int width = 0, height = 0;  // the window's size (0: as it was)
  double quit_after = 0;      // s (0: when it is closed). The window then does not take the keyboard from anybody.
  struct Shot {
    std::string file;  // .png
    double at = 0;     // s after the start
  };
  std::vector<Shot> shots;    // what is on the screen, picture and menu
  std::string wrong;          // what cannot be done of it, in words; "": nothing
};
Command read_command(const std::vector<std::string> &args);  // without the program's own name

// ---- a channel's name, typed: a band's letter, then its number ----
class TypedChannel {
public:
  static constexpr double kGiveUpS = 2;  // with nothing typed for so long, what there is of it goes

  // c was typed at `now` (s). False: it is no part of a channel's name, and may be a shortcut. picked: the channel whose
  // name it completes. (A second letter takes the first one's place.)
  bool typed(char c, double now, std::optional<Channel> &picked);
  bool give_up();         // Esc. True: there was something
  bool look(double now);  // true: it has just been given up, for the time gone by
  const std::string &text() const { return _text; }  // "R"
  double until() const { return _until; }            // when it will be given up (infinity: there is nothing)

private:
  static constexpr double kNever = 1e300;
  std::string _text;
  double _until = kNever;
};
// That channel tuned: on the system the settings are on, unless only analog video has it (HDZero has no B3).
void choose_typed(Settings &s, const Channel &ch);

// ---- where the window goes ----
struct Area {
  int x = 0, y = 0, w = 0, h = 0;
  bool operator==(const Area &) const = default;
};
struct ScreenArea {
  Area free;          // what the system leaves of it for windows
  int title_bar = 0;  // how high a window's is there
};
// The window's inside (its title bar is over it), as it was when it was last closed, on the screens there are now (the
// main one first). It stays where it was if enough of its title bar can be seen to take hold of; else, and where it never
// was anywhere (x and y -1), it goes to the middle of the main one. No larger than its screen, no smaller than `least`.
Area window_area(Area was, const std::vector<ScreenArea> &screens, int least_w, int least_h);

// ---- how the picture reaches the screen ----
// After a start, a resize or a change to full screen Windows needs a second or two until a window's picture goes
// straight to the screen, or the display does not know: that is not worth a word, and even less advice.
class SettledPath {
public:
  static constexpr double kSettledS = 3;
  void again(double now);  // the window is another one from now on
  WindowInfo::Path look(Display::Path path, double now);

private:
  Display::Path _now = Display::Path::Unknown;
  double _since = 0;
  WindowInfo::Path _said = WindowInfo::Path::Unknown;
};

// ---- the title ----
// "fpvDROID · HDZero R4"; the name alone before a channel was ever picked.
std::string window_title(const Settings &s);

}  // namespace kp::desk
