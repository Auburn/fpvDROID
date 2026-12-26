// fpvDROID desktop: the session's rules, without its thread: what the radio does now (a scan, a channel, the Spectrum
// tab's sweep, a USB check), what a change of a setting asks of it, and what the menu is told (AppState). The Android
// app's MainActivity, less the activity. session.h runs it on a thread; the tests by hand, with a clock they move.
//
// All of it is called from one thread, but for state(). An action does what it says at once; turn() then does what is due
// by the clock, and looks at the radio: every kPollMs, and soon after anything has happened.
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "actions.h"
#include "busy_program.h"
#include "channels.h"
#include "dev_tools.h"
#include "dvr_control.h"
#include "engine.h"
#include "keeping_up.h"
#include "link.h"
#include "ports.h"
#include "radio_status.h"
#include "record/recorder.h"
#include "settings.h"
#include "state.h"
#include "update_check.h"
#include "usb_check.h"
#include "usb_loss.h"
#include "usb_stops.h"
#include "watch_figures.h"

namespace kp::desk {

class SessionCore final : public Actions {
public:
  static constexpr int64_t kPollMs = 250;
  // After something has happened the radio is looked at again at once, but no more often than this: a slider that is
  // dragged has something happen at every frame of the menu.
  static constexpr int64_t kSoonestMs = 30;
  // The screen is kept on for so long after the last picture: with nobody at the keyboard it would else go dark at the
  // first fade of a flight.
  static constexpr int64_t kScreenOnMs = 60'000;
  static constexpr size_t kNotices = 8;  // how many are kept for a reader who has not looked for a while

  // Work that blocks, by what it may hold up: the adapter's calls each other, files each other, and the rest (an encoder
  // looked for, the web, a folder opened by the system).
  struct Workers {
    Worker &usb, &files, &asks;
  };
  // post: has what it is given done in one of the next turns; called from any thread, also after this has ended.
  // changed: state() is another one.
  SessionCore(Engine &engine, Recorder &recorder, SettingsStore &settings, const SystemPorts &system, Workers workers,
              std::function<void(std::function<void()>)> post, std::function<void()> changed, Build build = {});
  ~SessionCore() override;

  void start();
  void turn();
  int64_t turn_at() const;        // when turn() has something to do, if nothing happens before
  void happened() { _soon = true; }  // an action, or a finished job, has been carried out
  void stop();                    // a clip under way is saved, the adapter let go of
  bool ended() const { return _ended; }  // ... and that is done
  std::shared_ptr<const AppState> state() const;  // any thread

  const LinkStatus &link() const { return _link.status(); }

  void bus_changed() { _link.bus_changed(); }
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
  using Mode = RadioStatus::Mode;

  int64_t now() const { return _system.now_ms(); }
  bool testing() const { return _check && _check->running(); }  // the radio is on a stream test: no channel meanwhile
  bool radio_free() const { return _link.running() && !testing() && !_stopping; }
  void say(const std::string &notice);

  void show_channel();
  void show_view();
  std::optional<Channel> channel_at(double mhz) const;
  double channel_hz() const;
  void watch(bool fresh);
  void start_sweep();
  void sync_sweep();
  void resume(bool first_run = false);
  void adopt(double mhz, bool hdzero);

  void link_changed();
  void radio_up();
  void test_over();

  void look();
  AppState radio_state();
  void ask_who_is_busy(bool behind, double load);
  void words_of_watch(AppState &a, const RadioStatus &st, const std::string &channel, bool behind);
  void keep_screen(const AppState &a);
  void publish(AppState a);

  Engine &_engine;
  SettingsStore &_settings;
  const SystemPorts &_system;
  Workers _workers;
  const std::function<void()> _changed;

  Link _link;
  DvrControl _dvr;
  UpdateCheck _update;
  std::unique_ptr<DevTools> _dev;    // (gone once the session is stopped)
  std::unique_ptr<UsbCheck> _check;
  KeepingUp _keeping_up;
  BusyProgram _busy;               // ... and which other program it is busy with
  std::string _busy_said;          // what the status line says of it ("": nothing now)
  UsbLoss _usb_loss;
  UsbStops _usb_stops;
  std::string _usb_stop;           // the last of them, in words
  WatchFigures _figures;

  // What the radio is doing: what its status last said, or what it has been told to do since (a call takes effect in the
  // radio before it returns). None: no radio is running, or its status did not say.
  std::optional<Mode> _mode;
  std::vector<Found> _found;       // what the last scan saw
  bool _nothing_found = false;     // ... and it came back empty
  std::optional<int64_t> _scanned_at;  // when it began
  // The Spectrum tab wants the radio sweeping: from when Sweep is pressed until a channel is picked, it is stopped, or
  // the tab is left.
  bool _sweep_on = false, _spectrum_shown = false;
  bool _unreadable = false;        // the last status was not JSON
  LinkStatus _link_was;            // as the USB check was last told of it
  struct View {
    float aspect = 0;
    int fit = 0;
    float scale = 0;
    bool operator==(const View &) const = default;
  } _view;                         // as last given to the engine
  std::optional<int64_t> _screen_until;  // it is kept on until then (none: it is not)

  std::vector<std::string> _notices;
  uint64_t _notice_seq = 0;

  bool _soon = false;
  int64_t _looked_at = 0, _look_at = 0;
  bool _stopping = false, _ended = false, _files_done = false;

  mutable std::mutex _m;
  std::shared_ptr<const AppState> _state;  // (under _m)
};

}  // namespace kp::desk
