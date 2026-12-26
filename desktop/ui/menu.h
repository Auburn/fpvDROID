// fpvDROID desktop: all that is drawn in the window besides the picture: the menu docked at its left (the six tabs, the
// status line, the adapter's set-up), and what lies over the picture or in the black beside it with the menu away (the
// info section, the Record button, trouble, the buttons that come with the pointer). The Android app's MenuView.kt and its
// pages: the same tabs, rows, order and words.
//
// It reads the AppState and the settings, changes the settings itself, and says so by the Actions. It knows neither SDL
// nor the session: tools/ui_shots.cpp draws every page of it from made-up states. The window's thread.
#pragma once
#include <functional>
#include <memory>
#include <string>

#include "app/actions.h"
#include "app/settings.h"
#include "app/state.h"
#include "display/layout.h"

namespace kp::desk {

// What the window knows and the session does not.
struct WindowInfo {
  bool fullscreen = false;
  // How the picture gets to the screen, for the View and Signal tabs (Screen::status; settled for some seconds: not
  // known for a moment after each resize)
  enum class Path { Unknown, Direct, Composited } path = Path::Unknown;
  std::string display;     // "Direct3D 11"
  float refresh_hz = 0;    // 0: not known
  std::string trouble;     // Screen::trouble
  std::string typed;       // a channel's name being typed ("R"): shown over the picture until it is one, or given up
  // Where things are kept, as the user would find them: the clips while Settings::dvr_folder is "", and captures, logs and
  // reports (dev_folder). "": not known.
  std::string clips_folder, files_folder;
  bool operator==(const WindowInfo &) const = default;
};

class Menu {
public:
  Menu(SettingsStore &settings, Actions &actions);
  ~Menu();
  Menu(const Menu &) = delete;

  // The part of the window that is the picture's, by the settings as they are (Screen::set_stage). In pixels.
  Rect stage(int width, int height, float scale) const;
  // Everything of one frame: called inside UiHost::frame.
  void build(const AppState &state, const WindowInfo &window, int width, int height);

  // ---- from the window's shortcuts ----
  void show_tab(Tab t);       // opens the menu if it is closed
  void show_menu(bool open);
  bool menu_open() const;
  void next_info();           // the info section: none, minimal, full
  void pointer_over_picture();  // the pointer moved there: the buttons over the picture come up for 3 s
  // Whether anything lies over the picture that goes away by itself: the window hides the pointer with it.
  bool buttons_up() const;

  // Another folder for the clips: what the dialog of on_pick_clips_folder came to. (DvrPage::save_in)
  void save_clips_in(const std::string &folder);

  // ---- what it asks of the window ----
  std::function<void(bool on)> on_fullscreen;
  // The system's dialog for another folder for the clips: what was chosen goes to save_clips_in(). Not set: the DVR tab
  // only says where they are.
  std::function<void()> on_pick_clips_folder;

private:
  struct Impl;
  std::unique_ptr<Impl> _i;
};

}  // namespace kp::desk
