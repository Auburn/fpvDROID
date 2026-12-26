// fpvDROID desktop: the menu's machinery: Dear ImGui (layout state, input, text), the fonts, and the rasteriser that makes
// an image of what it draws. It knows neither the window nor the picture: input comes in as plain calls (sdl_input.h makes
// them out of SDL's events), and what comes out is an image as large as the window, with what changed in it
// (Screen::set_ui takes both as they are). One thread, the window's.
//
//   host.mouse_moved(x, y);  ...
//   if (host.wanted_at() <= now) {
//     const UiHost::Frame &f = host.frame(w, h, scale, now, [&] { menu.build(); });
//     if (!f.changed.empty()) screen.set_ui(f.rgba, f.width, f.height, f.stride, f.changed.data(), int(f.changed.size()));
//   }
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "display/layout.h"

namespace kp::desk {

// The keys the menu knows something to do with. All others are Other.
enum class Key {
  Other,
  Tab, Left, Right, Up, Down, PageUp, PageDown, Home, End,  // about the menu
  Delete, Backspace, Space, Enter, Escape,
  A, C, V, X, Y, Z,  // with Ctrl, in a field
};
enum KeyMods { kNoMods = 0, kCtrl = 1, kShift = 2, kAlt = 4, kSuper = 8 };

class UiHost {
public:
  UiHost();
  ~UiHost();
  UiHost(const UiHost &) = delete;
  UiHost &operator=(const UiHost &) = delete;

  // ---- a frame ----
  struct Frame {
    const uint8_t *rgba = nullptr;  // premultiplied R G B A, good until the next frame
    int width = 0, height = 0;
    size_t stride = 0;
    std::vector<RectI> changed;     // what of it is new; empty: nothing is
  };
  // Builds the menu (`build` calls ImGui and widgets.h, in pixels of the window) and draws what of it changed. width,
  // height: the window's pixels; scale: how many of them a dp takes (the display's scale: 1.5 at 150 %); now: a steady
  // clock (s), the one wanted_at() is in.
  const Frame &frame(int width, int height, float scale, double now, const std::function<void()> &build);
  // When the next frame is due, on the same clock: soon, while something moves or input has come in (never sooner than
  // 1/240 s after the last); later, for a caret or a tooltip; infinity: only when something it shows has changed, which the
  // app knows and this does not. Waiting until then, or for the next event, is all that is asked of the app's loop.
  double wanted_at() const;

  // ---- input, in the window's pixels. Each answers whether the menu takes it: if not, it is the picture's. ----
  // A button that went down on one of the two is that one's until it comes up again, wherever the pointer is by then.
  bool mouse_moved(float x, float y);
  void mouse_left();  // the pointer left the window
  bool mouse_button(int button, bool down, float x, float y);  // 0 left, 1 right, 2 middle
  bool wheel(float dx, float dy);  // in notches; up is positive
  // The keys the menu takes: all while there is text to enter or a dialog, Tab, and those that move about in it or work a
  // control once Tab or an arrow has shown where the keyboard is. The rest are the app's shortcuts.
  bool key(Key k, bool down, int mods);
  bool text(const char *utf8);
  void focus(bool on);  // the window has the keyboard, or no longer (what was held down is let go of)

  // Whether the menu is there (as of the last frame); and whether the pointer is on it, or drags something of it
  bool over(float x, float y) const;
  bool pointer_inside() const;
  // The keyboard's place in the menu goes away (the menu closes)
  void leave_keyboard();

  // ---- what it asks of the window ----
  enum class Cursor { Arrow, Text, Hand, ResizeAcross };
  Cursor cursor() const;       // while the pointer is over the menu
  bool wants_text() const;     // a field is being typed in...
  RectI text_place() const;    // ... here
  void set_clipboard(std::function<std::string()> get, std::function<void(const std::string &)> set);

  // ---- dialogs (dialogs.h) ----
  bool dialog_open() const;
  void close_dialog();         // as Cancel does

  // For tests: the next frame's image is drawn whole.
  void redraw_all();

private:
  std::unique_ptr<struct Core> _c;
};

}  // namespace kp::desk
