// fpvDROID desktop, Linux: what the display asks of the X server itself, beside what EGL does: the window's visual (an
// EGL config has to have the same one), its monitor's refresh rate, and whether a compositor stands between it and the
// screen.
//
// A connection of its own: the window is the same one for every client of the server, and the toolkit's thread may
// stand in its connection for as long as it likes. One for all windows, one after the other, until the process ends:
// EGL's display hangs on it. Xlib's names are kept out of here (None, Status, Always).
#pragma once
#include <string>

namespace kp::desk {

class X11Side {
public:
  // toolkit: its Display *, for the name of the server alone.
  bool open(void *toolkit, unsigned long window, std::string &why);

  void *connection() const { return _display; }  // for EGL: a Display *
  unsigned long window() const { return _window; }
  unsigned long visual() const { return _visual; }

  // As they were at most a second ago.
  float refresh_hz(double now) { return look(now), _hz; }
  // How what is presented reaches the screen. Unknown: there is a compositor, and the window covers a whole monitor;
  // most of them then stand aside, and none says so.
  enum class Way { Direct, Composited, Unknown };
  Way way(double now) { return look(now), _way; }

private:
  void look(double now);

  void *_display = nullptr;
  unsigned long _window = 0, _visual = 0, _compositor = 0;  // _compositor: the selection that one holds
  bool _randr = false;
  double _looked = 0;
  float _hz = 0;
  Way _way = Way::Unknown;
};

}  // namespace kp::desk
