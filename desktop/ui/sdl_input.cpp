#include "sdl_input.h"

#include <SDL3/SDL.h>

#include <cmath>
#include <string>

namespace kp::desk {
namespace {

Key key_of(SDL_Keycode k) {
  switch (k) {
    case SDLK_TAB: return Key::Tab;
    case SDLK_LEFT: return Key::Left;
    case SDLK_RIGHT: return Key::Right;
    case SDLK_UP: return Key::Up;
    case SDLK_DOWN: return Key::Down;
    case SDLK_PAGEUP: return Key::PageUp;
    case SDLK_PAGEDOWN: return Key::PageDown;
    case SDLK_HOME: return Key::Home;
    case SDLK_END: return Key::End;
    case SDLK_DELETE: return Key::Delete;
    case SDLK_BACKSPACE: return Key::Backspace;
    case SDLK_SPACE: return Key::Space;
    case SDLK_RETURN:
    case SDLK_KP_ENTER: return Key::Enter;
    case SDLK_ESCAPE: return Key::Escape;
    case SDLK_A: return Key::A;
    case SDLK_C: return Key::C;
    case SDLK_V: return Key::V;
    case SDLK_X: return Key::X;
    case SDLK_Y: return Key::Y;
    case SDLK_Z: return Key::Z;
    default: return Key::Other;
  }
}

int mods_of(SDL_Keymod m) {
  return (m & SDL_KMOD_CTRL ? kCtrl : 0) | (m & SDL_KMOD_SHIFT ? kShift : 0) | (m & SDL_KMOD_ALT ? kAlt : 0) |
         (m & SDL_KMOD_GUI ? kSuper : 0);
}

bool function_key(SDL_Keycode k) { return (k >= SDLK_F1 && k <= SDLK_F12) || (k >= SDLK_F13 && k <= SDLK_F24); }

int button_of(Uint8 b) {
  return b == SDL_BUTTON_LEFT ? 0 : b == SDL_BUTTON_RIGHT ? 1 : b == SDL_BUTTON_MIDDLE ? 2 : -1;
}

}  // namespace

SdlInput::SdlInput(SDL_Window *window, UiHost &host) : _window(window), _host(host) {
  const SDL_SystemCursor shapes[4] = {SDL_SYSTEM_CURSOR_DEFAULT, SDL_SYSTEM_CURSOR_TEXT, SDL_SYSTEM_CURSOR_POINTER,
                                      SDL_SYSTEM_CURSOR_EW_RESIZE};
  for (int i = 0; i < 4; i++) _cursors[i] = SDL_CreateSystemCursor(shapes[i]);  // (in UiHost::Cursor's order)
  host.set_clipboard(
      [] {
        char *text = SDL_GetClipboardText();
        std::string out = text ? text : "";
        SDL_free(text);
        return out;
      },
      [](const std::string &text) { SDL_SetClipboardText(text.c_str()); });
}

SdlInput::~SdlInput() {
  _host.set_clipboard({}, {});
  for (SDL_Cursor *c : _cursors)
    if (c) SDL_DestroyCursor(c);
}

float SdlInput::pixels() const {
  const float d = SDL_GetWindowPixelDensity(_window);
  return d > 0 ? d : 1;
}

float SdlInput::scale() const {
  const float s = SDL_GetWindowDisplayScale(_window);
  return s > 0 ? s : 1;
}

void SdlInput::size(int &width, int &height) const { SDL_GetWindowSizeInPixels(_window, &width, &height); }

bool SdlInput::event(const SDL_Event &e) {
  const SDL_WindowID mine = SDL_GetWindowID(_window);
  switch (e.type) {
    case SDL_EVENT_MOUSE_MOTION:
      // (a finger on a touch screen comes as the mouse too: SDL makes one of the other)
      return e.motion.windowID == mine && _host.mouse_moved(e.motion.x * pixels(), e.motion.y * pixels());
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP: {
      if (e.button.windowID != mine) return false;
      const bool ours =
          _host.mouse_button(button_of(e.button.button), e.button.down, e.button.x * pixels(), e.button.y * pixels());
      // a drag is followed outside the window for as long as it lasts
      if (ours) SDL_CaptureMouse(e.button.down);
      return ours;
    }
    case SDL_EVENT_MOUSE_WHEEL: {
      if (e.wheel.windowID != mine) return false;
      // SDL gives it as the system has it set, "natural" scrolling with the sign turned already: as it comes is right
      return _host.wheel(-e.wheel.x, e.wheel.y);
    }
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
      if (e.key.windowID != mine || function_key(e.key.key)) return false;
      // (the system's repeats of a key held down change nothing: the menu repeats it by itself)
      return _host.key(key_of(e.key.key), e.key.down, mods_of(e.key.mod));
    case SDL_EVENT_TEXT_INPUT: return e.text.windowID == mine && _host.text(e.text.text);
    case SDL_EVENT_WINDOW_MOUSE_LEAVE:
      if (e.window.windowID == mine) _host.mouse_left();
      return false;
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
    case SDL_EVENT_WINDOW_FOCUS_LOST:
      if (e.window.windowID == mine) _host.focus(e.type == SDL_EVENT_WINDOW_FOCUS_GAINED);
      return false;
    default: return false;
  }
}

void SdlInput::after_frame() {
  if (_host.pointer_inside()) {  // over the picture its shape is the app's (it may be hidden there)
    const int want = static_cast<int>(_host.cursor());
    if (want != _shown && _cursors[want]) SDL_SetCursor(_cursors[want]);
    _shown = want;
  } else {
    if (_shown > 0) SDL_SetCursor(_cursors[0]);
    _shown = -1;
  }
  if (const bool typing = _host.wants_text(); typing != _typing) {
    _typing = typing;
    if (typing) SDL_StartTextInput(_window);
    else SDL_StopTextInput(_window);
  }
  if (_typing) {  // where an input method puts its list
    const RectI at = _host.text_place();
    const float d = pixels();
    const SDL_Rect r{static_cast<int>(at.x0 / d), static_cast<int>(at.y0 / d), static_cast<int>(at.width() / d) + 1,
                     static_cast<int>(at.height() / d) + 1};
    SDL_SetTextInputArea(_window, &r, 0);
  }
}

}  // namespace kp::desk
