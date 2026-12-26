// fpvDROID desktop: the USB check of the Developer options: whether this computer's USB link carries the adapter's data as
// fast as it comes, at 40 and then at 20 MS/s, what that says in plain words, and a report of it to send with a bug
// report. The Android app's UsbCheck.kt and UsbReport.kt, over rate_check.h's arithmetic. All on the session's thread.
#pragma once
#include <functional>
#include <memory>

#include "engine.h"
#include "link_state.h"
#include "ports.h"
#include "radio_status.h"
#include "settings.h"
#include "state.h"

namespace kp::desk {

class UsbCheck {
public:
  // link: how the adapter stands now. over: the radio is the app's again.
  UsbCheck(Engine &engine, SettingsStore &settings, const SystemPorts &system, Worker &worker,
           std::function<LinkStatus()> link, std::function<void()> over);
  ~UsbCheck();
  bool start();          // false: one is running or being saved
  void stop();           // taken back: nothing is saved
  bool running() const;  // the radio is this check's, or would be if it were there
  void radio_up();       // the radio is up, at the start or again
  void link_changed();   // the link has changed, and there is no radio for now
  void note(const RadioStatus &st);  // each status, before anything is made of it
  void poll();           // after note(), or without a radio; it may end here
  UsbCheckState state() const;

private:
  struct Impl;
  std::unique_ptr<Impl> _i;
};

}  // namespace kp::desk
