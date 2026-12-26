// fpvDROID desktop: the session's thread, and the ways to it from the window's. See session.h; what it does there is
// session_core.cpp's.
#include "session.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string_view>
#include <thread>
#include <utility>

#include "session_core.h"
#include "thread_worker.h"

namespace kp::desk {

namespace {
using std::chrono::milliseconds;
constexpr milliseconds kStopWait{9000}, kLeaveWait{1000};  // (stop() is back after 10 s at the most)

// What is to be done on the session's thread, in order. Held by all who may still have something to say to it: once the
// session is over, saying it is saying it to nobody.
class Inbox {
public:
  void post(std::function<void()> what) { put("", std::move(what)); }
  // For what reads all it is to do from the settings, or is the same each time: one of that name still waiting is not
  // done twice, but in this one's place. So a slider that is dragged leaves one behind, however slowly the radio takes
  // them.
  void post_once(std::string_view name, std::function<void()> what) { put(name, std::move(what)); }

  // Those that have come, after `most` at the latest.
  std::deque<std::function<void()>> take(milliseconds most) {
    std::unique_lock l(_m);
    _cv.wait_for(l, most, [&] { return !_all.empty() || (_ending && !_told) || _left; });
    _told = _ending;
    std::deque<std::function<void()>> all;
    for (Item &i : _all) all.push_back(std::move(i.what));
    _all.clear();
    return all;
  }

  // ---- the end: asked for, waited for, and given up ----
  void end() { say(_ending); }
  bool ending() const { return is(_ending); }
  void leave() { say(_left); }  // nobody waits any more: touch nothing, and go
  bool left() const { return is(_left); }
  void over() {
    say(_over);
    const std::lock_guard l(_m);
    _all.clear();
  }
  bool wait_over(milliseconds most) {
    std::unique_lock l(_m);
    return _cv.wait_for(l, most, [&] { return _over; });
  }

private:
  struct Item {
    std::string_view name;
    std::function<void()> what;
  };
  void put(std::string_view name, std::function<void()> what) {
    {
      const std::lock_guard l(_m);
      if (_over || _left) return;
      if (!name.empty()) std::erase_if(_all, [&](const Item &i) { return i.name == name; });
      _all.push_back({name, std::move(what)});
    }
    _cv.notify_all();
  }
  void say(bool &flag) {
    {
      const std::lock_guard l(_m);
      flag = true;
    }
    _cv.notify_all();
  }
  bool is(const bool &flag) const {
    const std::lock_guard l(_m);
    return flag;
  }

  mutable std::mutex _m;
  std::condition_variable _cv;
  std::deque<Item> _all;
  bool _ending = false, _told = false, _left = false, _over = false;
};
}  // namespace

struct Session::Impl {
  // The thread's too: where the driver hangs in one of its calls, it is left behind with all of this.
  struct Run {
    Run(Engine &engine, Recorder &recorder, SettingsStore &settings, SystemPorts ports, std::function<void()> changed)
        : system(std::move(ports)),
          to_window(std::move(changed)),
          core(engine, recorder, settings, system, {usb, files, asks}, post, [this] {
            const std::lock_guard l(quiet_m);
            if (!quiet && to_window) to_window();
          }) {}

    const SystemPorts system;
    const std::function<void()> to_window;
    std::mutex quiet_m;
    bool quiet = false;  // the window has gone
    const std::shared_ptr<Inbox> inbox = std::make_shared<Inbox>();
    const std::function<void(std::function<void()>)> post = [inbox = inbox](std::function<void()> f) {
      inbox->post(std::move(f));
    };
    ThreadWorker usb{post}, files{post}, asks{post};
    SessionCore core;
    bool whole_end = false;  // (written before over(), read after it)

    void work() {
      core.start();
      while (!core.ended()) {
        for (auto &what : inbox->take(milliseconds(std::max<int64_t>(0, core.turn_at() - system.now_ms())))) {
          if (inbox->left()) break;
          what();
          core.happened();
        }
        if (inbox->left()) return inbox->over();
        if (inbox->ending()) core.stop();
        core.turn();
      }
      whole_end = true;
      inbox->over();
    }
  };
  std::shared_ptr<Run> run;
  std::thread thread;
  bool hangs = false;

  void once(std::string_view name, void (SessionCore::*what)()) {
    run->inbox->post_once(name, [&core = run->core, what] { (core.*what)(); });
  }
};

Session::Session(Engine &engine, Recorder &recorder, SettingsStore &settings, SystemPorts system,
                 std::function<void()> changed)
    : _i(std::make_unique<Impl>()) {
  _i->run = std::make_shared<Impl::Run>(engine, recorder, settings, std::move(system), std::move(changed));
}

Session::~Session() { stop(); }

void Session::start() {
  if (_i->thread.joinable() || _i->run->inbox->ending()) return;
  _i->thread = std::thread([run = _i->run] { run->work(); });
}

void Session::stop() {
  if (!_i->thread.joinable()) return;
  Impl::Run &run = *_i->run;
  run.inbox->end();
  if (!run.inbox->wait_over(kStopWait)) {
    run.inbox->leave();
    if (!run.inbox->wait_over(kLeaveWait)) {  // it is the session's own thread that hangs
      const std::lock_guard l(run.quiet_m);
      run.quiet = true;
      _i->hangs = true;
      _i->thread.detach();
      return;
    }
  }
  _i->thread.join();
  _i->hangs = !run.whole_end;
}

bool Session::hangs() const { return _i->hangs; }

std::shared_ptr<const AppState> Session::state() const { return _i->run->core.state(); }

void Session::bus_changed() {
  _i->run->inbox->post_once("bus", [&core = _i->run->core] { core.bus_changed(); });
}

// ---------------------------------------------------------------------------------------- the actions
void Session::tune() { _i->once("tune", &SessionCore::tune); }
void Session::scan() { _i->once("scan", &SessionCore::scan); }
void Session::view() { _i->once("view", &SessionCore::view); }
void Session::picture() { _i->once("picture", &SessionCore::picture); }
void Session::signal() { _i->once("signal", &SessionCore::signal); }
void Session::spectrum_span() { _i->once("span", &SessionCore::spectrum_span); }
void Session::count_clips() { _i->once("count", &SessionCore::count_clips); }
void Session::open_clips_folder() { _i->once("clips folder", &SessionCore::open_clips_folder); }
void Session::stop_capture() { _i->once("stop capture", &SessionCore::stop_capture); }
void Session::save_logs() { _i->once("logs", &SessionCore::save_logs); }
void Session::open_dev_folder() { _i->once("dev folder", &SessionCore::open_dev_folder); }
void Session::status_action() { _i->once("status", &SessionCore::status_action); }
void Session::set_up_adapter() { _i->once("set up", &SessionCore::set_up_adapter); }
void Session::give_adapter_back() { _i->once("give back", &SessionCore::give_adapter_back); }
void Session::pick_adapter() { _i->once("pick", &SessionCore::pick_adapter); }
void Session::open_update() { _i->once("update", &SessionCore::open_update); }
void Session::skip_update() { _i->once("skip", &SessionCore::skip_update); }

// On and off are two things: each may have ended something.
void Session::sweep(bool on) {
  _i->run->inbox->post_once(on ? "sweep" : "no sweep", [&core = _i->run->core, on] { core.sweep(on); });
}
void Session::spectrum_shown(bool on) {
  _i->run->inbox->post_once(on ? "spectrum" : "no spectrum", [&core = _i->run->core, on] { core.spectrum_shown(on); });
}

// These two do something else the second time (stop what the first began).
void Session::record() {
  _i->run->inbox->post([&core = _i->run->core] { core.record(); });
}
void Session::usb_check() {
  _i->run->inbox->post([&core = _i->run->core] { core.usb_check(); });
}
void Session::capture(double seconds, bool again) {
  _i->run->inbox->post([&core = _i->run->core, seconds, again] { core.capture(seconds, again); });
}

}  // namespace kp::desk
