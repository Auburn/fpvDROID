// fpvDROID desktop: what the menu can ask of the app. The Android app's MenuView.Listener. The menu changes the settings
// itself (SettingsStore) and then says which kind of thing changed. Main thread; none of these waits for anything.
#pragma once
#include <string>

namespace kp::desk {

class Actions {
public:
  virtual ~Actions() = default;
  virtual void tune() = 0;     // a channel was picked (channel_mhz, band, hdzero)
  virtual void scan() = 0;
  virtual void record() = 0;   // the Record button: start, or stop
  virtual void view() = 0;     // aspect, scaling, size
  virtual void picture() = 0;  // a picture switch
  virtual void signal() = 0;   // rate, gain, diversity, tuning, repair
  // The Spectrum tab's Sweep: on, or off again. (On a phone opening the tab starts it; here the picture beside the menu
  // goes on until this is asked for.) Picking a channel, or tune(), ends it.
  virtual void sweep(bool on) = 0;
  virtual void spectrum_span() = 0;         // the tab shows another span
  virtual void spectrum_shown(bool on) = 0;  // the tab is on screen: AppState::spectrum is wanted
  virtual void count_clips() = 0;            // the DVR tab was opened, or the space for clips changed
  virtual void open_clips_folder() = 0;
  virtual void capture(double seconds, bool again) = 0;
  virtual void stop_capture() = 0;
  virtual void save_logs() = 0;
  virtual void usb_check() = 0;              // begin it, or stop the one under way
  virtual void open_dev_folder() = 0;
  virtual void status_action() = 0;          // the status line's: try again
  virtual void set_up_adapter() = 0;         // AppState::setup: the driver (Windows) or the rule (Linux)
  virtual void give_adapter_back() = 0;      // ... and undone: a Wi-Fi adapter again
  virtual void pick_adapter() = 0;           // Settings::adapter changed
  virtual void open_update() = 0;            // the release's page
  virtual void skip_update() = 0;
};

}  // namespace kp::desk
