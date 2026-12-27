// The session on its own thread (app/session.h): actions from another one, a burst of them, an end while the driver
// hangs, and all of it at once for a while, which is for the thread sanitizer to look at. No case depends on how fast this
// computer is: what is waited for has half a minute to come.
#include "app/session.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <random>
#include <thread>

#include "app/text.h"
#include "fake_engine.h"

using namespace kp::desk;
using namespace std::chrono_literals;

namespace {
using Clock = std::chrono::steady_clock;

bool comes(const std::function<bool()> &so) {
  for (const auto end = Clock::now() + 30s; Clock::now() < end; std::this_thread::sleep_for(2ms))
    if (so()) return true;
  return so();
}

// Shut, it holds whoever passes.
class Gate {
public:
  void shut() { set(true); }
  void open() { set(false); }
  void pass() {
    std::unique_lock l(_m);
    _inside++;
    _cv.wait(l, [&] { return !_shut; });
    _inside--;
  }
  int inside() const {
    const std::lock_guard l(_m);
    return _inside;
  }

private:
  void set(bool shut) {
    {
      const std::lock_guard l(_m);
      _shut = shut;
    }
    _cv.notify_all();
  }
  mutable std::mutex _m;
  std::condition_variable _cv;
  bool _shut = false;
  int _inside = 0;
};

// A session on real threads and the real clock.
struct Threaded {
  FakeEngine engine;
  FakeRecorder recorder;
  SettingsStore settings{""};
  TestFolder folder;
  std::mutex bus_m;
  std::vector<Adapter> bus{at_usb3()};
  Gate opening, asking;
  std::atomic<int> changes{0};
  Gate folders;  // the system's answer for the videos and the downloads folder
  std::unique_ptr<Session> session;

  explicit Threaded(bool slow_folders = false) {
    if (slow_folders) folders.shut();
    engine.recorder = &recorder;
    engine.in_open = [this] { opening.pass(); };
    engine.in_status = [this] { asking.pass(); };
    recorder.by_itself = true;
    settings.update([](Settings &s) { s.channel_mhz = 5760, s.band = 'F'; });
    SystemPorts p;
    p.now_ms = [] { return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count(); };
    p.list_adapters = [this] {
      const std::lock_guard l(bus_m);
      return bus;
    };
    p.set_up_adapter = [](const Adapter *) { return std::string(); };
    p.give_adapter_back = [](const Adapter *) { return GivenBack{}; };
    p.set_up_there = [] { return true; };
    p.who_has = [](const Adapter &) { return std::string("PlayRX"); };
    p.processor_use = [](bool answer) {
      std::this_thread::sleep_for(10ms);
      return answer ? ProcessorUse{0.97, {{"ffmpeg", 0.62}}} : ProcessorUse();
    };
    p.keep_screen_on = [](bool) {};
    p.videos_folder = [this] {
      folders.pass();
      return folder.path() + "/Videos";
    };
    p.downloads_folder = [this] {
      folders.pass();
      return folder.path() + "/Downloads";
    };
    p.log_file = [this] { return folder.path() + "/fpvdroid.log"; };
    p.system_line = [] { return std::string("a test's system"); };
    p.free_bytes = [](const std::string &) { return std::optional<int64_t>(50'000'000'000); };
    p.open_folder = p.open_url = [](const std::string &) { return true; };
    p.https_get = [](const std::string &, int) { return std::string(); };
    session = std::make_unique<Session>(engine, recorder, settings, p, [this] { changes++; });
  }
  void radio(const std::function<void(FakeEngine &)> &change) {
    const std::lock_guard l(engine._m);
    change(engine);
  }
  bool shows(const std::function<bool(const AppState &)> &so) {
    return comes([&] { return so(*session->state()); });
  }
  void plugged(std::vector<Adapter> now) {
    {
      const std::lock_guard l(bus_m);
      bus = std::move(now);
    }
    session->bus_changed();
  }
};

void it_runs_shows_what_it_does_and_ends() {
  Threaded t;
  CHECK(t.session->state() != nullptr);  // before the start, too
  t.session->start();
  CHECK(t.shows([](const AppState &a) { return a.radio_ready && a.headline == "F2 · 5760 MHz"; }));
  CHECK(t.changes > 0);
  t.radio([](FakeEngine &e) { e.locked = true; });
  CHECK(t.shows([](const AppState &a) { return a.record.kind == RecordState::Kind::Ready; }));
  t.session->record();
  CHECK(t.shows([](const AppState &a) { return a.record.kind == RecordState::Kind::Recording; }));
  t.plugged({});
  t.radio([](FakeEngine &e) { e.freeze_banks = true; });
  CHECK(t.shows([](const AppState &a) { return a.headline == "No adapter" && !a.notices.empty(); }));  // (the clip)
  t.radio([](FakeEngine &e) { e.freeze_banks = false; });
  t.plugged({at_usb3()});
  CHECK(t.shows([](const AppState &a) { return a.locked; }));
  t.session->record();
  CHECK(t.shows([](const AppState &a) { return a.record.kind == RecordState::Kind::Recording; }));
  t.session->stop();
  CHECK(!t.session->hangs() && !t.recorder.making());
  SAME(t.engine.count("open") + t.engine.count("close"), 4);
  const int after = t.changes;
  t.session->tune();  // to nobody
  t.session->bus_changed();
  t.session->stop();
  t.session.reset();
  SAME(t.changes.load(), after);
  SAME(t.engine.count("watch"), 2);
}

// Two answers of the system's, one on the session's thread and one on a worker's: who has the adapter, and what keeps the
// processor busy.
void it_names_the_program_in_the_way() {
  Threaded t;
  t.radio([](FakeEngine &e) { e.open_results = {"claim failed (adapter busy?)"}, e.dsp_load = 0.99; });
  t.session->start();
  CHECK(t.shows([](const AppState &a) { return a.detail == tr(Txt::link_in_use_by, {"PlayRX"}); }));
  CHECK(t.shows([](const AppState &a) { return a.radio_ready && a.detail == tr(Txt::overload_by, {"ffmpeg", 62}); }));
  t.session->stop();
  CHECK(!t.session->hangs());
}

// A videos or downloads folder on a network that does not answer: the session is made and started, and runs the adapter,
// all the same.
void a_system_slow_to_name_its_folders_holds_up_neither_the_start_nor_the_adapter() {
  const auto began = Clock::now();
  Threaded t(true);
  t.session->start();
  CHECK(Clock::now() - began < 5s);
  t.session->count_clips();  // (the DVR tab is the one open)
  CHECK(t.shows([](const AppState &a) { return a.radio_ready && a.headline == "F2 · 5760 MHz"; }));
  t.radio([](FakeEngine &e) { e.locked = true; });
  CHECK(t.shows([](const AppState &a) { return a.record.kind == RecordState::Kind::Ready; }));
  SAME(t.folders.inside(), 1);
  CHECK(!t.session->state()->clips.known);
  t.folders.open();
  CHECK(t.shows([](const AppState &a) { return a.clips.known; }));
  t.session->stop();
  CHECK(!t.session->hangs());
}

// A slider sends more than the radio takes: what waits is one of each kind, in the order they were last asked for.
void a_burst_of_actions_collapses_and_the_last_word_stands() {
  Threaded t;
  t.session->start();
  CHECK(t.shows([](const AppState &a) { return a.radio_ready; }));
  t.asking.shut();
  CHECK(comes([&] { return t.asking.inside() == 1; }));  // the session's thread is held in a status
  t.radio([](FakeEngine &e) { e.calls.clear(); });
  for (int i = 1; i <= 2000; i++) {
    t.settings.update([&](Settings &s) { s.gain_auto = false, s.gain_db = static_cast<float>(i % 45), s.channel_mhz = 5800; });
    t.session->signal();
    t.session->tune();
    t.session->scan();
    t.session->sweep(i % 2);
  }
  t.settings.update([](Settings &s) { s.gain_db = 7, s.channel_mhz = 5740; });
  t.session->signal();
  t.session->sweep(false);
  t.session->tune();
  t.asking.open();
  CHECK(comes([&] { return t.engine.last("watch") == "watch 5740 fresh"; }));
  CHECK(t.engine.count("signal") == 1 && t.engine.count("scan") == 1 && t.engine.count("sweep") <= 1);
  CHECK(t.engine.count("watch") <= 3);
  t.session->stop();
  // but each press of Record counts: on, off, on is on
  Threaded r;
  r.radio([](FakeEngine &e) { e.locked = true; });
  r.recorder.by_itself = false;
  r.session->start();
  CHECK(r.shows([](const AppState &a) { return a.record.kind == RecordState::Kind::Ready; }));
  r.session->record();
  r.session->record();
  CHECK(r.shows([](const AppState &a) { return a.record.kind == RecordState::Kind::Saving; }));
  r.recorder.finish();
  CHECK(r.shows([](const AppState &a) { return a.record.kind == RecordState::Kind::Ready; }));
}

// The driver never comes back from an open(), or the radio from a status: the end is there within ten seconds all the
// same, and says that something hangs.
void the_end_does_not_wait_for_a_driver_that_hangs() {
  struct End {
    bool held = false, said = false, back = false;
    Clock::duration took{};
  };
  const auto ends = [](Threaded &t, Gate &gate, End &e) {
    gate.shut();
    t.session->start();
    e.held = comes([&] { return gate.inside() == 1; });
    const auto from = Clock::now();
    t.session->stop();
    e.took = Clock::now() - from;
    e.said = t.session->hangs();
    t.session.reset();  // ... nor does the destructor
    gate.open();        // it is back after all, long after
    e.back = comes([&] { return gate.inside() == 0; });
  };
  // (kept to the program's end: a thread left behind may still be on its way out of them)
  static Threaded &a = *new Threaded, &b = *new Threaded;
  End opening, asking;
  std::thread other([&] { ends(a, a.opening, opening); });
  ends(b, b.asking, asking);
  other.join();
  for (const End &e : {opening, asking}) {
    CHECK(e.held && e.said && e.back);
    CHECK(e.took > 5s && e.took < 20s);  // (10 s: the rest is for a computer that is busy)
  }
  std::this_thread::sleep_for(200ms);
}

void ended_while_the_adapter_is_being_opened_it_is_closed_again() {
  Threaded t;
  t.opening.shut();
  t.session->start();
  CHECK(comes([&] { return t.opening.inside() == 1; }));
  std::thread later([&] {
    std::this_thread::sleep_for(300ms);
    t.opening.open();
  });
  t.session->stop();
  later.join();
  CHECK(!t.session->hangs());
  SAME(t.engine.order({"open", "close", "watch"}), "open close");
}

// Everything at once, from three threads, over an adapter that keeps failing.
void everything_at_once() {
  Threaded t;
  t.session->start();
  std::atomic<bool> stop{false};
  const auto user = [&](unsigned seed) {
    std::mt19937 any(seed);
    while (!stop) {
      const int n = static_cast<int>(any() % 1000);
      t.settings.update([&](Settings &s) {
        s.channel_mhz = n % 3 ? 5760 : 5800, s.hdzero = n % 7 == 0, s.auto_record = n % 2, s.scale = 0.5f + 0.001f * n;
        s.gain_db = static_cast<float>(n % 45), s.gain_auto = n % 5 == 0, s.dvr_keep_gb = n % 4;
      });
      Session &a = *t.session;
      switch (n % 23) {
        case 0: a.tune(); break;
        case 1: a.scan(); break;
        case 2: a.record(); break;
        case 3: a.view(); break;
        case 4: a.picture(); break;
        case 5: a.signal(); break;
        case 6: a.sweep(n % 2); break;
        case 7: a.spectrum_span(); break;
        case 8: a.spectrum_shown(n % 2); break;
        case 9: a.count_clips(); break;
        case 10: a.open_clips_folder(); break;
        case 11: a.capture(2, n % 2); break;
        case 12: a.stop_capture(); break;
        case 13: a.save_logs(); break;
        case 14: a.usb_check(); break;
        case 15: a.open_dev_folder(); break;
        case 16: a.status_action(); break;
        case 17: a.set_up_adapter(); break;
        case 18: if (n < 50) a.give_adapter_back(); break;
        case 19: a.pick_adapter(); break;
        case 20: a.open_update(); break;
        case 21: a.skip_update(); break;
        default: a.bus_changed(); break;
      }
      std::this_thread::sleep_for(std::chrono::microseconds(any() % 2000));
    }
  };
  std::thread one(user, 1), two(user, 2), reader([&] {
    size_t seen = 0;
    while (!stop) {
      const auto a = t.session->state();
      seen += a->headline.size() + a->notices.size() + a->found.size();
      std::this_thread::sleep_for(1ms);
    }
    CHECK(seen > 0);
  });
  std::mt19937 any(3);
  for (const auto end = Clock::now() + 4s; Clock::now() < end; std::this_thread::sleep_for(20ms)) {
    const unsigned n = any() % 40;
    t.radio([&](FakeEngine &e) {
      e.locked = n % 3;
      e.generation += n % 5 == 0;
      if (n == 1) e.stopped = "wedged";
      if (n == 2) e.stopped = "other";
      if (n == 3) e.rx_state = "lost";
      if (n == 4) e.open_results = {"boom"};
      if (n == 5) e.switch_results = {"requested"};
      if (n == 6) e.open_results = {"claim failed (adapter busy?)"};
      if (n > 35) e.dsp_load = n % 2 ? 0.99 : 0.3;
      if (e.mode == "scan" && n > 20) e.finish_scan({{5800, "F4", 20}});
    });
    if (n == 6) t.plugged({});
    if (n > 30) t.plugged({at_usb3(), at_usb3("7")});
  }
  stop = true;
  one.join();
  two.join();
  reader.join();
  t.session->stop();
  CHECK(!t.session->hangs());
  CHECK(!t.engine.is_open && !t.recorder.making());
  CHECK(t.engine.count("open") > 0 && t.engine.count("watch") > 0);
}
}  // namespace

int main() {
  it_runs_shows_what_it_does_and_ends();
  it_names_the_program_in_the_way();
  a_system_slow_to_name_its_folders_holds_up_neither_the_start_nor_the_adapter();
  a_burst_of_actions_collapses_and_the_last_word_stands();
  ended_while_the_adapter_is_being_opened_it_is_closed_again();
  the_end_does_not_wait_for_a_driver_that_hangs();
  everything_at_once();
  return done("session_thread_tests");
}
