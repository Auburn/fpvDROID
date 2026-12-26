// fpvDROID desktop: the window, and what runs in it: SDL's events, the menu beside the picture or over it, the
// shortcuts, full screen, and the window's place kept from one start to the next. It has the parts of the app made and
// ended in their order: the Screen, the Recorder, the radio (native_engine.h), the rules (app/session.h) and the menu
// (ui/menu.h).
//
// The main thread is all this file's, and waits for none of them: Windows holds it for as long as the user drags the
// title bar, and up to 50 ms when the computer is busy (MEASURED). The picture has its own way from the decoder to the
// screen, and the rules have their own thread.
#pragma once
#include <functional>
#include <memory>
#include <string>

#include "app/ports.h"
#include "app/settings.h"
#include "app/state.h"
#include "display/screen.h"
#include "one_app.h"
#include "shots.h"
#include "window_rules.h"

namespace kp::desk {

// What a test that works the app from outside is shown at the end of each of the window's turns, on its thread.
struct Turn {
  std::shared_ptr<const AppState> state;
  const WindowInfo &window;
  int menu_frames;  // built so far
  Screen &screen;
  Shots &shots;     // (they come where the command asks for any: else no Display is there that takes them)
};

// The app from the window's opening to its end; main thread. "": it was closed; else why there could be no window.
// (The settings are written when the last who has them lets go: this one does, at the end.)
std::string run_app(const Command &command, std::shared_ptr<SettingsStore> settings, SystemPorts system, OneApp &one,
                    std::function<void(const Turn &)> look = {});

}  // namespace kp::desk
