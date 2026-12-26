// fpvDROID desktop: the app without its window: what the radio does now (a scan, a channel, the Spectrum tab's sweep), the
// adapter's life (link.h), when clips are made (dvr_rules.h), the Developer options (dev_tools.h, usb_check.h), and what all
// of that comes to for the menu to show (AppState). The Android app's MainActivity, less the activity.
//
// It has a thread of its own, and every call to the Engine and the Recorder comes from there: the window's thread is held
// for as long as the user drags the title bar, and up to 50 ms by a busy computer (MEASURED), and the picture must not
// notice. The window calls the Actions, which are carried out in the session's next turn (at once), and reads state().
//
// What differs from the phone, on purpose: losing the focus or being covered stops nothing; the Spectrum tab sweeps only
// when asked to; the menu's being open or not is no business of the session's.
#pragma once
#include <functional>
#include <memory>

#include "actions.h"
#include "engine.h"
#include "ports.h"
#include "record/recorder.h"
#include "settings.h"
#include "state.h"

namespace kp::desk {

class Session final : public Actions {
public:
  // changed: state() is another one (from the session's thread: it may only wake the window's). All of these outlive it.
  Session(Engine &engine, Recorder &recorder, SettingsStore &settings, SystemPorts system, std::function<void()> changed);
  ~Session() override;  // stop()
  void start();
  // The end: a clip being made is saved, the adapter let go of. Returns when that is done, or after 10 s without it.
  void stop();
  // After stop(): it is back without the end, as the driver hangs in one of the Engine's calls still. The Engine and the
  // Recorder are then in use, and must not be destroyed: leave the process as it is (std::quick_exit).
  bool hangs() const;

  // What to show now: made anew at each poll (every 250 ms) and after each action, and the same one while nothing in it
  // has changed. Any thread; never null.
  std::shared_ptr<const AppState> state() const;
  // An adapter may have come or gone (watch_bus). Any thread.
  void bus_changed();

  // ---- Actions (window's thread; none waits) ----
  void tune() override;
  void scan() override;
  void record() override;
  void view() override;
  void picture() override;
  void signal() override;
  void sweep(bool on) override;
  void spectrum_span() override;
  void spectrum_shown(bool on) override;
  void count_clips() override;
  void open_clips_folder() override;
  void capture(double seconds, bool again) override;
  void stop_capture() override;
  void save_logs() override;
  void usb_check() override;
  void open_dev_folder() override;
  void status_action() override;
  void set_up_adapter() override;
  void give_adapter_back() override;
  void pick_adapter() override;
  void open_update() override;
  void skip_update() override;

private:
  struct Impl;
  std::unique_ptr<Impl> _i;
};

}  // namespace kp::desk
