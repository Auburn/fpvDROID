// fpvDROID desktop: what Windows has for a window and SDL does not see to. Nothing on the other systems.
#pragma once
#include <functional>

struct SDL_Window;

namespace kp::desk {

#if defined(_WIN32)
// The title bar dark, as the app is, whatever colour Windows' own windows have. Again after each change of its theme.
void dark_title(SDL_Window *w);
// ending() is called (on the window's thread) when Windows shuts down or the user signs out, just before it ends the
// process: what is to be saved has to be when it returns, within about 5 s.
void on_session_end(SDL_Window *w, std::function<void()> ending);
#else
inline void dark_title(SDL_Window *) {}
inline void on_session_end(SDL_Window *, std::function<void()>) {}  // (SIGTERM, SIGHUP: app_window.cpp)
#endif

}  // namespace kp::desk
