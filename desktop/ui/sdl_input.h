// fpvDROID desktop: SDL's events as the menu's input (host.h), and what the menu asks of the window (the pointer's shape,
// text to be typed, the clipboard) as SDL's calls. The one file of ui/ that knows SDL.
#pragma once
#include "host.h"

struct SDL_Window;
struct SDL_Cursor;
union SDL_Event;

namespace kp::desk {

class SdlInput {
public:
  SdlInput(SDL_Window *window, UiHost &host);
  ~SdlInput();
  SdlInput(const SdlInput &) = delete;
  SdlInput &operator=(const SdlInput &) = delete;

  // Every event of the window goes here first. True: the menu took it; else it is the app's (a shortcut), or the picture's.
  // The function keys never are the menu's: full screen and the like work whatever is open.
  bool event(const SDL_Event &e);
  // After each UiHost::frame: the pointer as the menu wants it, and the keyboard for text or no longer.
  void after_frame();

  // How many of the window's pixels a dp is (UiHost::frame's scale), and the window's size in pixels
  float scale() const;
  void size(int &width, int &height) const;

private:
  float pixels() const;  // of the window's own units: 2 on a Mac's fine screen, 1 on Windows
  SDL_Window *_window;
  UiHost &_host;
  SDL_Cursor *_cursors[4] = {};
  int _shown = -1;
  bool _typing = false;
};

}  // namespace kp::desk
