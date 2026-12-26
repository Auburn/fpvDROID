#include "frame.h"

#include <SDL3/SDL.h>

#include <windows.h>

#include <commctrl.h>
#include <dwmapi.h>

#include <utility>

namespace kp::desk {

namespace {
HWND handle(SDL_Window *w) {
  const SDL_PropertiesID p = SDL_GetWindowProperties(w);
  return static_cast<HWND>(SDL_GetPointerProperty(p, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
}

std::function<void()> g_ending;

LRESULT CALLBACK procedure(HWND w, UINT message, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
  if (message == WM_ENDSESSION && wp && g_ending) std::exchange(g_ending, {})();
  return DefSubclassProc(w, message, wp, lp);
}
}  // namespace

void dark_title(SDL_Window *w) {
  const BOOL dark = TRUE;
  DwmSetWindowAttribute(handle(w), DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof dark);  // (refused by old ones: light)
}

void on_session_end(SDL_Window *w, std::function<void()> ending) {
  g_ending = std::move(ending);
  SetWindowSubclass(handle(w), procedure, 1, 0);
}

}  // namespace kp::desk
