// The Developer options' USB check (app/usb_check.h): what it says and saves of a link that keeps up, and of those that do
// not, whatever the adapter does meanwhile. The Android app's UsbCheckScenariosTest, against a radio and a link that do as
// the test says (what is made of any figures: rate_check_tests).
#include "app/usb_check.h"

#include <algorithm>
#include <deque>
#include <fstream>
#include <iterator>
#include <random>
#include <regex>
#include <thread>

#include "app/dev_tools.h"
#include "app/rate_check.h"
#include "app/text.h"
#include "app/zip.h"
#include "checks.h"

using namespace kp::desk;
namespace fs = std::filesystem;

namespace {
using Kind = UsbCheckState::Kind;

std::string utf8(const fs::path &p) {
  const std::u8string s = p.u8string();
  return {s.begin(), s.end()};
}
std::string get(const fs::path &path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), {}};
}
bool has(const std::string &text, const std::string &what) { return text.find(what) != std::string::npos; }
bool like(const std::string &text, const std::string &pattern) { return std::regex_match(text, std::regex(pattern)); }

// ---------------------------------------------------------------------------------------- the stand-ins
struct HandWorker : Worker {
  std::deque<std::pair<std::function<void()>, std::function<void()>>> jobs;
  void run(const char *, std::function<void()> job, std::function<void()> done) override {
    jobs.emplace_back(std::move(job), std::move(done));
  }
  void work() {
    while (!jobs.empty()) {
      auto [job, done] = std::move(jobs.front());
      jobs.pop_front();
      job();
      done();
    }
  }
};

struct FakeEngine : Engine {
  struct Asked {
    int sel;
    double seconds;
    bool operator==(const Asked &) const = default;
  };
  std::vector<Asked> tests;
  std::vector<std::string> said;
  std::string test = "null", rx_state = "streaming";
  bool fallback = false;

  // The stream test as the status has it: `seconds` in, `lost` blocks lost in `bad` of them; also: more of its keys, or
  // others for those (the last of a name is the one read).
  void runs(int msps, double seconds, int bad = 0, int lost = 0, const std::string &also = "", bool done = false) {
    const int64_t expected = static_cast<int64_t>(seconds * msps * 1e6 / 8192);
    const auto n = [](auto v) { return std::to_string(v); };
    test = "{\"rate_msps\":" + n(msps) + ",\"tuned\":true,\"seconds\":" + n(seconds) + ",\"banks\":" + n(expected - lost) +
           ",\"expected\":" + n(expected) + ",\"lost\":" + n(lost) + ",\"reset_lost\":0,\"bad_seconds\":" + n(bad) +
           ",\"auto_leaves_s\":-1,\"longest_ms\":" + (lost ? "34" : "2") +
           ",\"stale\":0,\"holed\":0,\"unwedged\":0,\"restarts\":0,\"port_resets\":0,\"queue_dropped\":0,"
           "\"decode_dropped\":0,\"usb_core\":1,\"done\":" +
           (done ? "true" : "false") + (also.empty() ? "" : ",") + also + "}";
  }
  void finishes(int msps, int bad = 0, int lost = 0, const std::string &also = "") {
    runs(msps, 60, bad, lost, also, true);
  }

  void stream_test(int sel, double seconds) override {
    tests.push_back({sel, seconds});
    runs(sel == 1 ? 40 : 20, 0);
  }
  std::string status() override {
    return "{\"open\":true,\"usb3\":true,\"mode\":\"test\",\"rx_state\":\"" + rx_state + "\",\"fallback\":" +
           (fallback ? "true" : "false") + ",\"test\":" + test + "}";
  }
  void log(const std::string &line) override { said.push_back(line); }

  std::string usb3_switch(const Adapter &) override { return ""; }
  std::string open(const Adapter &) override { return ""; }
  void close() override {}
  bool superspeed() override { return true; }
  void scan(double, bool) override {}
  void watch(double, bool, bool) override {}
  void idle() override {}
  void sweep(double, double) override {}
  std::string spectrum(double, double) override { return "{}"; }
  bool set_signal(const Settings &) override { return false; }
  void set_picture(const Settings &) override {}
  void set_view(const Settings &) override {}
  void set_card_label(const std::string &) override {}
  void hold_picture(int) override {}
  int64_t picture_generation() override { return 0; }
  std::string latency() override { return "{}"; }
  void record_iq(double, const std::string &) override {}
  std::string recording() override { return "{}"; }
};

const Adapter kAdapter{2, "9.2.3", 0x0bda, 0xb812, 4, Adapter::Access::Ok, "WinUSB"};

struct Bench {
  fs::path home =
      fs::temp_directory_path() / file_path("fpvdroid usb Größe 測試 " + std::to_string(std::random_device()()));
  fs::path folder = home / "Downloads" / "fpvDROID";
  int64_t now = 5'000'000;
  FakeEngine engine;
  HandWorker worker;
  SettingsStore settings{""};
  LinkStatus link{};
  std::vector<Adapter> adapters{kAdapter};
  int over = 0;
  std::unique_ptr<UsbCheck> check;

  explicit Bench(LinkState at = LinkState::Running) {
    link.state = at;
    fs::create_directories(home / "Downloads");
    std::ofstream(home / "fpvdroid.log", std::ios::binary) << "12:00:00.000 I a line\r\n";  // (as Windows has it)
    SystemPorts p;
    p.now_ms = [this] { return now; };
    p.downloads_folder = [this] { return utf8(home / "Downloads"); };
    p.log_file = [this] { return utf8(home / "fpvdroid.log"); };
    p.system_line = [] { return std::string("Windows 11 26300, a processor"); };
    p.list_adapters = [this] { return adapters; };
    check = std::make_unique<UsbCheck>(
        engine, settings, p, worker, [this] { return link; },
        [this] {
          CHECK(!check->running());  // the radio is the app's again
          over++;
        });
  }
  ~Bench() {
    check.reset();
    remove_folder(home);
  }

  // One of the session's polls.
  void poll() {
    now += 250;
    if (link.state == LinkState::Running) check->note(*RadioStatus::parse(engine.status()));
    check->poll();
  }
  void advance(int64_t ms) {
    for (; ms > 0; ms -= 250) poll();
  }
  // The link says that there is no radio for now, or that there is one again.
  void goes(LinkState to, const std::string &message = "", const std::string &cause = "") {
    if (link.state == LinkState::Running) check->note(*RadioStatus::parse(engine.status()));  // (the status it went by)
    link = {to, message, cause};
    check->link_changed();
  }
  void unplugged() {
    adapters.clear();
    goes(LinkState::NoAdapter);
  }
  // It keeps dropping off USB, which is all that the status says by now, whatever the adapter is at.
  void keeps_dropping(LinkState meanwhile) {
    if (link.state == LinkState::Running) check->note(*RadioStatus::parse(engine.status()));
    link = {LinkState::Waiting, tr(Txt::link_keeps_dropping)};
    link.meanwhile = meanwhile;
    check->link_changed();
  }
  void comes_back(bool usb2 = false) {
    adapters = {kAdapter};
    link = {LinkState::Running};
    link.usb2 = usb2;
    check->radio_up();
  }
  // Begun, and the first rate `seconds` in with nothing lost.
  void at40(int seconds) {
    CHECK(check->start());
    engine.runs(40, 0.25);
    poll();
    advance(seconds * 1000 - 500);
    engine.runs(40, seconds);
    poll();
  }

  UsbCheckState state() const { return check->state(); }
  // "40 MS/s: 23 of 60 s", as the menu has it
  std::string shown() const {
    const UsbCheckState s = state();
    if (s.kind == Kind::Measuring) return tr(Txt::usb_check_progress, {s.msps, s.done_s, RateRun::kSeconds});
    if (s.kind == Kind::Waiting) return tr(Txt::usb_check_waiting, {s.msps});
    return "(" + std::to_string(static_cast<int>(s.kind)) + ") " + s.words;
  }
  std::vector<int> rates() const {
    std::vector<int> r;
    for (const auto &t : engine.tests) r.push_back(t.sel);
    return r;
  }
  std::string said;  // what came of it, once report() has been called
  // The report, once it is saved.
  std::string report() {
    CHECK(!check->running());
    SAME(state().kind, Kind::Saving);
    CHECK(!check->start());  // (not while that is being saved)
    worker.work();
    const UsbCheckState s = state();
    SAME(s.kind, Kind::Saved);
    CHECK(like(s.file, "fpvdroid-usb-check-\\d{8}-\\d{6}\\.txt"));
    said = s.words;
    const std::string text = get(folder / file_path(s.file));
    CHECK(text.starts_with("fpvDROID USB check, 20"));
    const size_t second = text.find('\n') + 1;
    SAME(text.substr(second, text.find('\n', second) - second), said);
    CHECK(has(text, "\nWindows 11 26300, a processor\n"));
    CHECK(has(text, "\nsettings: ") && has(text, "\n==== fpvdroid.log ====\n12:00:00.000 I a line\n"));
    return text;
  }
};

// A line of the report's table: what it says for each rate.
using Cells = std::vector<std::string>;
Cells figures(const std::string &text, const std::string &what) {
  const size_t at = text.find("\n" + what + "  ");
  if (at == std::string::npos) return {"(no such line)"};
  const std::string line = text.substr(at + 1 + what.size(), text.find('\n', at + 1) - at - 1 - what.size());
  Cells cells;
  for (size_t from = 0; (from = line.find_first_not_of(' ', from)) != std::string::npos;) {
    const size_t end = std::min(line.find("  ", from), line.size());
    cells.push_back(line.substr(from, end - from));
    from = end;
  }
  return cells;
}
size_t parts(const std::string &text) {  // the radio's own lines
  size_t n = 0;
  for (size_t at = 0; (at = text.find("\n{\"rate_msps\":", at)) != std::string::npos; at++) n++;
  return n;
}
std::string broke_once() { return tr(Plural::usb_check_breaks, 1, {1}); }
std::string both_good() { return "40 MS/s: no drops in 60 s. 20 MS/s: no drops in 60 s."; }

// ---------------------------------------------------------------------------------------- the adapter stays
void a_link_that_carries_40() {
  Bench b;
  SAME(b.state().kind, Kind::Idle);
  CHECK(b.check->start() && b.check->running());
  CHECK((b.engine.tests == std::vector<FakeEngine::Asked>{{1, 60}}));
  SAME(b.shown(), "40 MS/s: 0 of 60 s");
  CHECK(!b.check->start());  // one at a time
  b.engine.runs(40, 23.4);
  b.poll();
  SAME(b.shown(), "40 MS/s: 23 of 60 s");
  b.engine.finishes(40);
  b.poll();
  SAME(b.shown(), "20 MS/s: 0 of 60 s");
  CHECK((b.engine.tests == std::vector<FakeEngine::Asked>{{1, 60}, {2, 60}}));
  b.advance(2000);
  SAME(b.over, 0);
  b.engine.finishes(20);
  b.poll();
  SAME(b.over, 1);  // the app has the radio back at once, and the report is saved meanwhile
  const std::string text = b.report();
  SAME(b.said, both_good() + " The USB link carries 40 MS/s.");
  CHECK(like(text.substr(0, text.find('\n')), "fpvDROID USB check, \\d{8}-\\d{6}"));
  SAME(figures(text, "Measured"), (Cells{"60.0 s", "60.0 s"}));
  SAME(figures(text, "Data received"), (Cells{"100%", "100%"}));
  SAME(figures(text, "Blocks lost"), (Cells{"0 of 292968", "0 of 146484"}));
  SAME(figures(text, "Adapter opened again"), (Cells{"0", "0"}));
  CHECK(has(text, "\nAdapter: 0bda:b812 on USB 3, bus 2, port 9.2.3, driver WinUSB\n"));
  CHECK(has(text, "\nUSB interrupts: on core 1\n"));
  CHECK(has(text, "\nWhat happened:\n   0.0 s  40 MS/s\n   0.5 s  20 MS/s\n\n"));
  SAME(parts(text), size_t(2));
  // and again
  CHECK(b.check->start());
  SAME(b.engine.tests.size(), size_t(3));
}

// ---------------------------------------------------------------------------------------- it goes, and comes back
// The USB data path wedges 20 s in, and the app opens the adapter again: the check goes on for what is left of the
// minute, the time without the adapter is lost, and that the stream froze is held against the rate.
void the_link_freezes_in_the_middle() {
  Bench b;
  b.at40(20);
  b.engine.runs(40, 20.2, 0, 0, "\"restarts\":2,\"longest_ms\":480");
  b.goes(LinkState::Reopening, "", "the data path stopped");
  b.advance(3000);
  SAME(b.shown(), "40 MS/s: waiting for the adapter");
  b.comes_back();
  SAME(b.rates(), (std::vector<int>{1, 1}));
  const double left = b.engine.tests.back().seconds;
  CHECK(left > 36 && left < 37.5);
  b.engine.runs(40, 1);
  b.poll();
  CHECK(b.shown().starts_with("40 MS/s: 2"));
  b.advance(34'000);
  b.engine.runs(40, 35.3);
  b.advance(3000);
  // (the radio's clock began again with its first block: the minute is over before it says so)
  SAME(b.rates(), (std::vector<int>{1, 1, 2}));
  b.engine.finishes(20);
  b.poll();
  const std::string text = b.report();
  CHECK(like(b.said, "40 MS/s: drops in [3-5] of 60 s\\. 20 MS/s: no drops in 60 s\\. Set SDR sample rate to 20\\..*"));
  SAME(figures(text, "Measured"), (Cells{"60.0 s", "60.0 s"}));
  SAME(figures(text, "USB froze or stream failed"), (Cells{"1", "0"}));
  SAME(figures(text, "Adapter opened again"), (Cells{"1", "0"}));
  SAME(figures(text, "Adapter gone"), (Cells{"0", "0"}));
  // what the radio said last before it was closed: that is the fault itself
  SAME(figures(text, "Stream started again"), (Cells{"2", "0"}));
  SAME(figures(text, "Longest wait for a block"), (Cells{"480 ms", "2 ms"}));
  const Cells away = figures(text, "Time without the adapter");
  CHECK(away.size() == 2 && std::stod(away[0]) > 3 && std::stod(away[0]) < 5 && away[1] == "0.0 s");
  CHECK(has(text, "\n  20.0 s  the adapter: reopening; the data path stopped\n  23.0 s  the adapter is open again\n"));
  SAME(parts(text), size_t(3));  // a line of the radio's for each open
}

// It no longer answers, or was pulled: that says nothing of the rate. And the first rate is 40 again.
void the_adapter_stops_answering() {
  Bench b;
  b.at40(20);
  b.engine.rx_state = "lost";
  b.goes(LinkState::Reopening);
  b.advance(1000);
  b.engine.rx_state = "streaming";
  b.comes_back();
  b.engine.runs(40, 1);
  b.advance(37'000);
  SAME(b.rates(), (std::vector<int>{1, 1}));
  b.engine.runs(40, 37);
  b.advance(3000);
  b.engine.finishes(20);
  b.poll();
  const std::string text = b.report();
  SAME(figures(text, "Adapter gone"), (Cells{"1", "0"}));
  SAME(figures(text, "USB froze or stream failed"), (Cells{"0", "0"}));
  CHECK(b.said.ends_with("20 MS/s: no drops in 60 s. " + broke_once()));
}

// 20 MS/s streamed for a moment only, then the adapter was gone: that is no reason to go to 20.
void the_adapter_gone_as_the_second_rate_began() {
  Bench b;
  b.check->start();
  b.engine.finishes(40, 9, 100, "\"auto_leaves_s\":12");
  b.poll();
  b.engine.runs(20, 0.25);
  b.poll();
  b.advance(1750);
  b.engine.runs(20, 2);
  b.poll();
  b.unplugged();
  b.advance(10'250);
  b.report();
  CHECK(b.said.starts_with("40 MS/s: drops in 9 of 60 s. 20 MS/s: "));
  CHECK(b.said.ends_with(" 2 s. " + broke_once() + " " + tr(Txt::usb_check_gone)));
}

// The radio is up only as the time for a first block is over: it still gets a moment for one.
void a_radio_that_is_up_late() {
  Bench b(LinkState::Setup);
  b.link.setting_up = true;  // the user is being asked
  b.check->start();
  SAME(b.shown(), "40 MS/s: waiting for the adapter");
  b.advance(RateRun::kNoDataMs - 1000);
  b.goes(LinkState::Opening);
  b.comes_back();
  b.advance(2000);
  SAME(b.shown(), "40 MS/s: 0 of 60 s");
  b.engine.finishes(40);
  b.poll();
  SAME(b.rates(), (std::vector<int>{1, 2}));
}

void the_adapter_plugged_in_again_in_time() {
  Bench b;
  b.at40(20);
  b.unplugged();
  b.advance(5000);
  b.goes(LinkState::Opening);
  b.advance(6000);  // (it is not away while it is opened)
  b.comes_back();
  SAME(b.rates(), (std::vector<int>{1, 1}));
  CHECK(b.check->running() && b.worker.jobs.empty());
  b.engine.runs(40, 1);
  b.unplugged();
  b.advance(1000);
  b.comes_back();  // (with nothing said in between)
  b.advance(12'000);
  CHECK(b.check->running() && b.worker.jobs.empty());
}

// One status holds for all that such an adapter goes through. The check still goes by what that is: gone, it is held
// against the plug and not the rate; being opened, it is waited for; and the report has every step.
void an_adapter_that_keeps_dropping_off_usb() {
  Bench b;
  b.at40(20);
  b.keeps_dropping(LinkState::NoAdapter);
  b.advance(1000);
  b.keeps_dropping(LinkState::Opening);
  b.advance(1000);
  b.keeps_dropping(LinkState::NoAdapter);
  b.advance(1000);
  b.keeps_dropping(LinkState::Opening);
  b.advance(1000);
  b.comes_back();
  b.engine.runs(40, 1);
  b.advance(34'000);
  b.engine.runs(40, 35);
  b.advance(3000);
  SAME(b.rates(), (std::vector<int>{1, 1, 2}));
  b.engine.finishes(20);
  b.poll();
  const std::string text = b.report();
  CHECK(b.said.ends_with("20 MS/s: no drops in 60 s. " + broke_once()));
  SAME(figures(text, "Adapter gone"), (Cells{"1", "0"}));
  SAME(figures(text, "USB froze or stream failed"), (Cells{"0", "0"}));
  const std::string dropping = "; " + tr(Txt::link_keeps_dropping) + "\n";
  CHECK(has(text, "\n  20.0 s  the adapter: no adapter" + dropping + "  21.0 s  the adapter: opening" + dropping +
                      "  22.0 s  the adapter: no adapter" + dropping + "  23.0 s  the adapter: opening" + dropping +
                      "  24.0 s  the adapter is open again\n"));
  // an open under way as the time for a first block runs out is waited for, and after that what keeps happening is said
  Bench c(LinkState::Opening);
  c.check->start();
  c.advance(RateRun::kNoDataMs - 1000);
  c.keeps_dropping(LinkState::NoAdapter);
  c.keeps_dropping(LinkState::Opening);
  c.advance(4000);
  CHECK(c.check->running());
  c.keeps_dropping(LinkState::NoAdapter);
  c.advance(500);
  c.report();
  SAME(c.said, tr(Txt::link_keeps_dropping));
}

// The first rate's time runs out with the adapter away: the second waits for the radio.
void the_adapter_away_from_one_rate_to_the_next() {
  Bench b;
  b.at40(40);
  b.goes(LinkState::Waiting);
  b.advance(26'000);
  SAME(b.shown(), "20 MS/s: waiting for the adapter");
  SAME(b.rates(), (std::vector<int>{1}));
  b.goes(LinkState::Opening);
  b.comes_back();
  CHECK((b.engine.tests.back() == FakeEngine::Asked{2, 60}));
}

// Lost in the last seconds of the last rate, and back in time: waited for, and no word of its not coming back.
void the_adapter_gone_for_a_moment_at_the_end() {
  Bench b;
  b.check->start();
  b.engine.finishes(40);
  b.poll();
  b.engine.runs(20, 0.25);
  b.poll();
  b.advance(57'000);
  b.engine.runs(20, 57.25);
  b.poll();
  b.unplugged();
  b.advance(6000);
  SAME(b.shown(), "20 MS/s: waiting for the adapter");
  b.comes_back();
  b.poll();
  b.report();
  CHECK(like(b.said.substr(0, 66), "40 MS/s: no drops in 60 s\\. 20 MS/s: drops in [23] of 60 s\\. The.*"));
  CHECK(b.said.ends_with(broke_once()));
}

// At 40 MS/s nothing ever comes (a Galaxy Z Fold8's): the adapter is opened again and again, and 20 has its turn.
void a_rate_with_no_data() {
  Bench b;
  b.check->start();
  for (int n = 1; n <= 3; n++) {
    b.advance(9000);
    b.goes(LinkState::Reopening);
    b.advance(1000);
    b.comes_back();
    SAME(b.engine.tests.size(), static_cast<size_t>(n + 1));
  }
  b.advance(RateRun::kFirstBlockMs - 250);  // the last open still gets its moment
  SAME(b.rates().back(), 1);
  b.advance(500);
  SAME(b.rates().back(), 2);
  SAME(b.engine.tests.back().seconds, 60.0);
  b.engine.finishes(20);
  b.poll();
  const std::string text = b.report();
  SAME(b.said, "40 MS/s: no data. 20 MS/s: no drops in 60 s. " + tr(Txt::usb_check_use_20));
  SAME(figures(text, "Adapter opened again"), (Cells{"3", "0"}));
  SAME(figures(text, "Data received"), (Cells{"none", "100%"}));
}

// ... or it dies before it gets to 20 at all: then nothing is known of that.
void a_rate_never_got_to() {
  Bench b;
  b.check->start();
  b.advance(RateRun::kNoDataMs);
  SAME(b.rates(), (std::vector<int>{1, 2}));
  b.engine.runs(20, 0, 0, 0, "\"tuned\":false");
  b.advance(RateRun::kNoDataMs);
  b.report();
  SAME(b.said, "40 MS/s: no data. 20 MS/s: not tried.");
}

void a_stream_that_stops_for_good_ends_its_rate_too() {
  Bench b;
  b.at40(40);
  b.advance(26'000);
  SAME(b.rates(), (std::vector<int>{1, 2}));
  b.engine.finishes(20);
  b.poll();
  b.report();
  CHECK(b.said.starts_with("40 MS/s: drops in 20 of 60 s. 20 MS/s: no drops in 60 s."));
}

// ---------------------------------------------------------------------------------------- it does not come back
void the_adapter_gone_for_good() {
  Bench b;
  b.at40(12);
  b.unplugged();
  b.poll();
  SAME(b.shown(), "40 MS/s: waiting for the adapter");
  b.advance(9500);
  CHECK(b.check->running());
  b.advance(250);
  CHECK(!b.check->running());
  const std::string text = b.report();
  SAME(b.rates(), (std::vector<int>{1}));  // one rate begun, one spoken of
  SAME(b.said, "40 MS/s: no drops in 12 s. " + broke_once() + " " + tr(Txt::usb_check_gone));  // (the wait is no drop)
  SAME(figures(text, "Data received").size(), size_t(1));
  CHECK(has(text, "\nAdapter: none plugged in\n") && has(text, " s  the adapter: no adapter\n"));
}

// It comes back, but on USB 2, or nobody makes it usable again: that is what the report says.
void the_adapter_back_but_of_no_use() {
  Bench b;
  b.at40(12);
  b.unplugged();
  b.goes(LinkState::Opening);
  b.comes_back(true);
  CHECK(!b.check->running());
  const std::string text = b.report();
  CHECK(b.said.ends_with(broke_once() + " " + tr(Txt::usb_check_usb2)));
  CHECK(has(text, " s  the adapter: on USB 2\n"));
  SAME(b.engine.tests.size(), size_t(1));
}

void the_adapter_back_without_its_driver() {
  Bench b;
  b.at40(12);
  b.unplugged();
  b.adapters = {kAdapter};
  b.link.setup = SetupNeeded::Driver;
  b.goes(LinkState::Setup);
  b.link.setup = SetupNeeded::Driver;
  b.advance(10'000);
  b.report();
  CHECK(b.said.ends_with(broke_once() + " " + tr(Txt::status_driver_detail)));
}

// ---------------------------------------------------------------------------------------- no radio to begin with
// On USB 2 there is no stream to measure: the report says so at once, for whoever is to find out why.
void without_a_radio_it_says_why_at_once() {
  Bench b;
  b.link.usb2 = true;
  b.adapters[0].speed = 3;
  b.check->start();
  std::string text = b.report();
  SAME(b.over, 1);
  CHECK(b.engine.tests.empty());
  SAME(b.said, tr(Txt::usb_check_usb2));
  CHECK(has(text, "\nAdapter: 0bda:b812 on USB 2, bus 2") && has(text, "  the adapter: on USB 2\n"));
  CHECK(!has(text, "Data received") && !has(text, "As the radio counted it"));

  b.link = {LinkState::NoAdapter};
  b.adapters.clear();
  b.check->start();
  b.report();
  SAME(b.said, tr(Txt::status_no_adapter_detail));

  b.link = {LinkState::NoAdapter, "The one chosen is not here."};
  b.check->start();
  b.report();
  SAME(b.said, "The one chosen is not here.");

  b.link = {LinkState::Setup};
  b.link.setup = SetupNeeded::Access;
  b.adapters = {kAdapter};
  b.adapters[0].access = Adapter::Access::Denied;
  b.adapters[0].driver = "";
  b.check->start();
  text = b.report();
  SAME(b.said, tr(Txt::status_access_detail));
  CHECK(has(text, "port 9.2.3 (no right to open it)\n") && has(text, "  the adapter: no access\n"));

  // the program that has it is named in the report as on the screen, and nowhere else
  b.link = {LinkState::Waiting, tr(Txt::link_in_use_by, {"Google Chrome"}), "permission denied"};
  b.link.in_use = true;
  b.check->start();
  b.advance(RateRun::kNoDataMs + RateRun::kOpenMs);
  text = b.report();
  SAME(b.said, tr(Txt::link_in_use_by, {"Google Chrome"}));
  CHECK(has(text, "  the adapter: in use by another program; Google Chrome is using the adapter."));

  b.link = {LinkState::Failed, "It cannot be opened.", "LIBUSB_ERROR_IO"};
  b.check->start();
  text = b.report();
  SAME(b.said, "It cannot be opened.");
  CHECK(has(text, "  the adapter: failed; It cannot be opened.; LIBUSB_ERROR_IO\n"));
}

// An adapter that never opens is tried for a while; the reason is said, even where the check ends within another try.
void an_adapter_that_does_not_open() {
  Bench b(LinkState::Waiting);
  b.link.message = tr(Txt::link_no_start);
  b.check->start();
  SAME(b.shown(), "40 MS/s: waiting for the adapter");
  b.advance(RateRun::kNoDataMs - 6000);
  b.goes(LinkState::Opening);
  b.advance(12'000);
  CHECK(b.check->running());  // that try is waited for
  b.advance(RateRun::kOpenMs);
  b.report();
  SAME(b.said, tr(Txt::link_no_start));
  CHECK(b.engine.tests.empty());
}

void an_adapter_that_is_opening_for_ever() {
  Bench b(LinkState::Opening);
  b.check->start();
  b.advance(RateRun::kNoDataMs + RateRun::kOpenMs);
  b.report();
  SAME(b.said, tr(Txt::usb_check_no_start, {30}));
  // the same once it has been set up: that is no longer what is wrong
  Bench c(LinkState::Setup);
  c.link.setting_up = true;
  c.check->start();
  c.advance(5000);
  c.goes(LinkState::Opening);
  c.advance(RateRun::kNoDataMs + RateRun::kOpenMs);
  c.report();
  SAME(c.said, tr(Txt::usb_check_no_start, {30}));
}

void set_up_never_done_is_what_is_said() {
  Bench b(LinkState::Setup);
  b.link.setting_up = true;
  b.check->start();
  b.advance(RateRun::kNoDataMs);
  b.report();
  SAME(b.said, "Setting up the adapter. " + tr(Txt::status_setting_up_detail));
}

// Begun while the adapter is still being opened: that it goes for a moment is waited out as later on.
void the_adapter_gone_for_a_moment_before_it_ever_opened() {
  Bench b(LinkState::Waiting);
  b.check->start();
  b.unplugged();
  b.advance(2000);
  SAME(b.shown(), "40 MS/s: waiting for the adapter");
  b.goes(LinkState::Opening);
  b.comes_back();
  SAME(b.rates(), (std::vector<int>{1}));
  b.poll();
  CHECK(b.check->running() && b.worker.jobs.empty());
}

// ---------------------------------------------------------------------------------------- ended from outside
void stopped_by_hand() {
  Bench b;
  b.check->start();
  b.engine.runs(40, 5);
  b.poll();
  b.check->stop();
  SAME(b.over, 1);
  SAME(b.state().kind, Kind::Idle);
  b.advance(70'000);
  b.check->stop();
  b.check->radio_up();
  b.check->link_changed();
  SAME(b.over, 1);
  SAME(b.engine.tests.size(), size_t(1));
  CHECK(b.worker.jobs.empty());
}

void asked_for_again_while_it_waits() {
  Bench b;
  b.at40(20);
  b.goes(LinkState::Reopening);
  CHECK(!b.check->start());
  b.advance(1000);
  b.comes_back();
  SAME(b.rates(), (std::vector<int>{1, 1}));
  CHECK(b.engine.tests.back().seconds < 40);
}

void auto_at_20_before_it_is_noted() {
  Bench b;
  b.engine.fallback = true;
  b.check->start();
  b.advance(500);  // (once)
  b.engine.finishes(40);
  b.poll();
  b.engine.finishes(20);
  b.poll();
  const std::string text = b.report();
  const std::string note = "(Auto had gone to 20 MS/s before this check)";
  CHECK(has(text, note) && text.find(note) == text.rfind(note));
}

void combine_is_told_from_best() {
  for (const bool combine : {true, false}) {
    Bench b;
    b.settings.update([&](Settings &s) { s.diversity = combine ? DiversityChoice::Combine : DiversityChoice::Best; });
    b.check->start();
    b.engine.finishes(40);
    b.poll();
    b.engine.finishes(20, 0, 0, "\"decode_dropped\":9000");
    b.poll();
    b.report();
    SAME(has(b.said, tr(Txt::usb_check_phone_slow_best)), combine);
  }
}

void a_report_that_cannot_be_saved_says_why_with_the_result() {
  Bench b;
  std::ofstream(b.folder) << "a file of that name";
  b.check->start();
  b.engine.finishes(40);
  b.poll();
  b.engine.finishes(20);
  b.poll();
  b.worker.work();
  SAME(b.state().kind, Kind::Failed);
  SAME(b.state().words, both_good() + " The USB link carries 40 MS/s. Not saved: Cannot create the file");
  CHECK(b.check->start());
}

void what_comes_back_after_the_end_is_nobodys() {
  Bench b;
  b.check->start();
  b.engine.finishes(40);
  b.poll();
  b.engine.finishes(20);
  b.poll();
  const size_t said = b.engine.said.size();
  b.check.reset();
  b.worker.work();
  SAME(b.engine.said.size(), said);
}
}  // namespace

int main() {
  a_link_that_carries_40();
  the_link_freezes_in_the_middle();
  the_adapter_stops_answering();
  the_adapter_gone_as_the_second_rate_began();
  a_radio_that_is_up_late();
  the_adapter_plugged_in_again_in_time();
  an_adapter_that_keeps_dropping_off_usb();
  the_adapter_away_from_one_rate_to_the_next();
  the_adapter_gone_for_a_moment_at_the_end();
  a_rate_with_no_data();
  a_rate_never_got_to();
  a_stream_that_stops_for_good_ends_its_rate_too();
  the_adapter_gone_for_good();
  the_adapter_back_but_of_no_use();
  the_adapter_back_without_its_driver();
  without_a_radio_it_says_why_at_once();
  an_adapter_that_does_not_open();
  an_adapter_that_is_opening_for_ever();
  set_up_never_done_is_what_is_said();
  the_adapter_gone_for_a_moment_before_it_ever_opened();
  stopped_by_hand();
  asked_for_again_while_it_waits();
  auto_at_20_before_it_is_noted();
  combine_is_told_from_best();
  a_report_that_cannot_be_saved_says_why_with_the_result();
  what_comes_back_after_the_end_is_nobodys();
  return done("usb_check_tests");
}
