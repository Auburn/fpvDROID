// fpvDROID desktop: the Signal tab's Developer options: IQ captures, alone or one after another, each made into one zip,
// and the logs. The Android app's DevTools.kt and AppLogs.kt. All on the session's thread, but for the jobs given to the
// Workers (saving a capture of a gigabyte takes seconds, and the folder may be slow to answer).
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "engine.h"
#include "ports.h"
#include "settings.h"
#include "state.h"

namespace kp::desk {

class DevTools {
public:
  // files: the worker that makes the zips and writes the logs. asks: the one that asks for the folder and looks into it.
  // say: a notice for the user.
  DevTools(Engine &engine, SettingsStore &settings, const SystemPorts &system, Worker &files, Worker &asks,
           std::function<void(const std::string &)> say);
  ~DevTools();  // a capture under way stays as its three files
  // Once, at the start: captures that an earlier run left so are made into their zips, and each is told of.
  void finish_left();
  // The next `seconds` of the watched channel's samples, and `again` and again until stop_capture(). Not while
  // state().capturing().
  void start_capture(double seconds, bool again);
  void stop_capture();  // the one under way runs to its end and is saved; one still waiting for samples is taken back
  void save_logs();
  void poll();          // at each of the session's polls, whatever the adapter is doing
  // As the DevState the menu shows; its msps is what the settings ask a watch to run at (on USB 2, what that carries).
  // Its folder is "" until the folder has been asked for (a capture, the logs, finish_left()).
  DevState state() const;

private:
  struct Impl;
  std::unique_ptr<Impl> _i;
};

// What a log saved, a capture's zip and a USB check's report have in them (AppLogs.kt): the version, system_line(), the
// settings as they are, and the end of this run's log and of the last one's. The user's own folder is "~" in it.
std::string logs_text(const Settings &s, const SystemPorts &system);
// "20261225-134602", of now on the wall clock
std::string file_stamp();
// Where those files go (<Downloads>/fpvDROID), made if it is not there; "": it cannot be.
std::string dev_folder(const SystemPorts &system);
// `text` as the file `name` there, whole or not at all. Blocks. why: "", or in words why it is not there; cause: the
// same for the log; folder: dev_folder(), as it was found for it.
struct Kept {
  std::string why, cause, folder;
};
Kept keep_text(const SystemPorts &system, const std::string &name, const std::string &text);

}  // namespace kp::desk
