// fpvDROID desktop: the USB check and its report. See usb_check.h.
//
// It is for the computers with which the link goes wrong. So it goes on when the adapter is lost and opened again (which
// the link sees to), counts what that cost, and always ends: a rate is over RateRun::kSeconds after its first block, or
// RateRun::kNoDataMs after it was begun if none came (a little later where one may be near), and all of it once the
// link has had no adapter to open for kGoneMs. With nothing to open as it is begun, or the adapter on a USB 2 link, which
// has room for neither rate, the report says that at once.
#include "usb_check.h"

#include <cstdio>
#include <iterator>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "dev_tools.h"
#include "rate_check.h"
#include "status_words.h"
#include "text.h"
#include "text_format.h"

namespace kp::desk {

namespace {
constexpr int64_t kGoneMs = 10'000;  // the link has had nothing to open for so long: the check ends

// What happened, at_ms into the check.
struct Event {
  int64_t at_ms;
  std::string what;
};

// Nothing but the user ends it.
bool given_up(const LinkStatus &l) {
  return l.state == LinkState::NoAdapter || l.state == LinkState::Failed ||
         (l.state == LinkState::Setup && !l.setting_up);
}

const char *name_of(const LinkStatus &l) {
  switch (l.at()) {
    case LinkState::NoAdapter: return "no adapter";
    case LinkState::Setup:
      return l.setting_up ? "being set up" : l.setup == SetupNeeded::Access ? "no access" : "no driver";
    case LinkState::Switching: return "switching to USB 3";
    case LinkState::Opening: return "opening";
    case LinkState::Reopening: return "reopening";
    case LinkState::Running: return "running";
    case LinkState::Waiting: return l.in_use ? "in use by another program" : "waiting for another try";
    case LinkState::Failed: return "failed";
  }
  return "";
}

// "0bda:b812 on USB 3, bus 2, port 9.2.3, driver WinUSB".
std::string words_of(const Adapter &a) {
  const char *speed = a.speed >= 5   ? "USB 3 (10 Gbit/s or more)"
                      : a.speed == 4 ? "USB 3"
                      : a.speed == 3 ? "USB 2"
                      : a.speed > 0  ? "USB 1"
                                     : "a link of unknown speed";
  char ids[20];
  std::snprintf(ids, sizeof ids, "%04x:%04x", a.vid & 0xffff, a.pid & 0xffff);
  std::string s = std::string(ids) + " on " + speed + ", bus " + std::to_string(a.bus) + ", port " + a.port;
  if (!a.driver.empty()) s += ", driver " + a.driver;
  switch (a.access) {
    case Adapter::Access::Ok: break;
    case Adapter::Access::WrongDriver: s += " (not one fpvDROID can use)"; break;
    case Adapter::Access::Denied: s += " (no right to open it)"; break;
    case Adapter::Access::Busy: s += " (in use)"; break;
  }
  return s;
}

// The head of the text file, before the logs: what came of the check in `words`, the computer and its adapters, each
// rate's figures side by side and what happened when. In English whatever the app's language is, but for the words.
std::string report_text(const std::string &words, const std::vector<RateCheck> &rates, const std::vector<Event> &events,
                        const std::string &saved, const SystemPorts &system) {
  std::string text = "fpvDROID USB check, " + saved + "\n" + words + "\n\n" + system.system_line() + "\n";
  const std::vector<Adapter> adapters = system.list_adapters();
  for (const Adapter &a : adapters) text += "Adapter: " + words_of(a) + "\n";
  if (adapters.empty()) text += "Adapter: none plugged in\n";
  int core = -1;  // (where the system says which it is)
  for (const RateCheck &r : rates)
    for (const auto &p : r.parts) core = p.usb_core >= 0 ? p.usb_core : core;
  if (core >= 0) text += "USB interrupts: on core " + std::to_string(core) + "\n";
  text += "Please say in your report which adapter it is, which of the computer's USB ports it is in, whether there is a "
          "hub or a cable in between, and whether the same adapter works in another port or on another computer.\n\n";
  if (!rates.empty()) {
    for (const std::string &line : usb_report_table(rates)) text += line + "\n";
    text += "\n";
  }
  text += "What happened:\n";
  for (const Event &e : events)
    text += fill_in("%6.1f s  %s\n", {static_cast<double>(e.at_ms) / 1000, e.what});
  text += "\n";
  if (!rates.empty()) {
    text += "As the radio counted it, a line for each time the adapter was opened:\n";
    for (const RateCheck &r : rates)
      for (const auto &p : r.parts) text += p.json + "\n";
    text += "\n";
  }
  return text;
}
}  // namespace

struct UsbCheck::Impl {
  Engine &engine;
  SettingsStore &settings;
  const SystemPorts system;
  Worker &worker;
  const std::function<LinkStatus()> link;
  const std::function<void()> over;
  // What comes back from the worker once this has gone is nobody's.
  const std::shared_ptr<int> here = std::make_shared<int>();
  UsbCheckState came_of_it;  // the last check's, over or being saved

  // One check, from its start to its report.
  struct Run {
    int64_t started_at;
    std::vector<Event> events;
    std::vector<RateCheck> rates;    // those over
    RateRun rate;                    // the one under way
    std::optional<int64_t> gone_at;  // the link has had nothing to open since
    bool was_up = false;             // there has been a radio
    // what was last wrong with the link, and in words
    std::optional<std::pair<LinkState, std::string>> trouble;
  };
  std::optional<Run> run;  // (finish() ends it: whoever calls that has done with it)

  Impl(Engine &e, SettingsStore &s, const SystemPorts &ports, Worker &w, std::function<LinkStatus()> l,
       std::function<void()> o)
      : engine(e), settings(s), system(ports), worker(w), link(std::move(l)), over(std::move(o)) {}

  int64_t now() const { return system.now_ms(); }

  void say(const std::string &what) {
    run->events.push_back({now() - run->started_at, what});
    engine.log("usbtest: " + what);
  }

  bool start() {
    if (run || came_of_it.kind == UsbCheckState::Kind::Saving) return false;
    engine.log("usbtest: 40 MS/s and 20 MS/s, " + std::to_string(RateRun::kSeconds) + " s each");
    const int64_t t = now();
    run.emplace(Run{t, {}, {}, RateRun(kCheckedRates[0].msps, t), {}, false, {}});
    say(std::to_string(kCheckedRates[0].msps) + " MS/s");
    if (link().state == LinkState::Running) {
      radio_up();
    } else {
      link_changed();
      if (run->gone_at) finish(now());  // (nothing to wait for)
    }
    return true;
  }

  void stop() {
    if (!run) return;
    engine.log("usbtest: stopped");
    run.reset();
    came_of_it = {};
    over();
  }

  // The radio is up, at the start or again: on with the rate, for what is left of its time.
  void radio_up() {
    if (!run) return;
    if (link().usb2) {
      say("the adapter: on USB 2");
      run->trouble = {LinkState::Running, tr(Txt::usb_check_usb2)};
      return finish(now());
    }
    if (run->was_up) say("the adapter is open again");
    run->gone_at.reset();
    const bool more = stream(run->was_up);
    run->was_up = true;
    if (!more) rate_over();
  }

  // The radio put on the rate under way; false: there is nothing left of its time.
  bool stream(bool again) {
    const auto left = run->rate.stream(now(), again);
    if (left) engine.stream_test(kCheckedRates[run->rates.size()].sel, *left);
    return left.has_value();
  }

  void link_changed() {
    if (!run) return;
    const LinkStatus l = link();
    run->rate.lost(l.at() == LinkState::NoAdapter);
    std::string what = std::string("the adapter: ") + name_of(l);
    for (const std::string &more : {l.message, l.cause})
      if (!more.empty()) what += "; " + more;
    say(what);
    if (given_up(l) || l.state == LinkState::Waiting || l.state == LinkState::Setup) {
      const AppState words = link_words(l);
      run->trouble = {l.state, l.setting_up ? words.headline + ". " + words.detail : words.detail};
    } else if (run->trouble && run->trouble->first == LinkState::Setup) {
      run->trouble.reset();  // (it is set up)
    }
    if (given_up(l)) run->gone_at = now();
    else run->gone_at.reset();
  }

  void note(const RadioStatus &st) {
    if (!run) return;
    if (st.fallback && run->rates.empty() && !run->rate.said()) say("(Auto had gone to 20 MS/s before this check)");
    run->rate.note(st, now());
  }

  void poll() {
    if (!run) return;
    const int64_t t = now();
    const LinkState l = link().at();
    if (run->gone_at) {
      if (t - *run->gone_at >= kGoneMs) finish(*run->gone_at);  // (measured until then: what followed is a wait)
    } else if (run->rate.over(t, l == LinkState::Opening || l == LinkState::Reopening)) {
      if (run->was_up) rate_over();
      else finish(t);
    }
  }

  void rate_over() {
    if (run->rates.size() + 1 == std::size(kCheckedRates)) return finish(now());
    run->rates.push_back(run->rate.result(now()));
    const int msps = kCheckedRates[run->rates.size()].msps;
    run->rate = RateRun(msps, now());
    say(std::to_string(msps) + " MS/s");
    if (link().state == LinkState::Running) stream(false);  // (else radio_up() does)
  }

  // What is wrong with the link as the check ends, if anything is.
  std::string link_now() const {
    const LinkState l = link().state;
    if (l == LinkState::NoAdapter) return tr(Txt::usb_check_gone);
    return run->trouble && run->trouble->first == l ? run->trouble->second : "";
  }

  // Over, the last rate measured `until` then, and its report to be saved.
  void finish(int64_t until) {
    run->rates.push_back(run->rate.result(until));
    std::string counted;
    for (const RateCheck &r : run->rates)
      for (const auto &p : r.parts) counted += (counted.empty() ? "" : " | ") + p.json;
    engine.log("usbtest: all done: " + counted);
    // (without a radio there is nothing to say of the rates: what the link said, then)
    const std::string words =
        run->was_up      ? usb_verdict(run->rates, settings.get().diversity == DiversityChoice::Combine, link_now())
        : run->trouble   ? run->trouble->second
                         : tr(Txt::usb_check_no_start, {RateRun::kNoDataMs / 1000});
    save(words, run->was_up ? std::move(run->rates) : std::vector<RateCheck>{}, std::move(run->events));
    run.reset();
    over();
  }

  void save(const std::string &words, std::vector<RateCheck> rates, std::vector<Event> events) {
    came_of_it = {};
    came_of_it.kind = UsbCheckState::Kind::Saving;
    const std::string stamp = file_stamp(), file = "fpvdroid-usb-check-" + stamp + ".txt";
    const auto kept = std::make_shared<Kept>();
    worker.run("USB check save",
               [=, rates = std::move(rates), events = std::move(events), s = settings.get(), ports = system] {
                 *kept = keep_text(ports, file, report_text(words, rates, events, stamp, ports) + logs_text(s, ports));
               },
               [this, there = std::weak_ptr(here), kept, words, file] {
                 if (there.expired()) return;
                 if (kept->why.empty()) {
                   engine.log("usbtest: saved as " + file);
                   came_of_it.kind = UsbCheckState::Kind::Saved;
                   came_of_it.words = words, came_of_it.file = file;
                 } else {
                   engine.log("usbtest: not saved: " + kept->cause);
                   came_of_it.kind = UsbCheckState::Kind::Failed;
                   came_of_it.words = words + " " + tr(Txt::dev_capture_not_saved, {kept->why});
                 }
               });
  }
};

UsbCheck::UsbCheck(Engine &engine, SettingsStore &settings, const SystemPorts &system, Worker &worker,
                   std::function<LinkStatus()> link, std::function<void()> over)
    : _i(std::make_unique<Impl>(engine, settings, system, worker, std::move(link), std::move(over))) {}
UsbCheck::~UsbCheck() = default;

bool UsbCheck::start() { return _i->start(); }
void UsbCheck::stop() { _i->stop(); }
bool UsbCheck::running() const { return _i->run.has_value(); }
void UsbCheck::radio_up() { _i->radio_up(); }
void UsbCheck::link_changed() { _i->link_changed(); }
void UsbCheck::note(const RadioStatus &st) { _i->note(st); }
void UsbCheck::poll() { _i->poll(); }
UsbCheckState UsbCheck::state() const { return _i->run ? _i->run->rate.state(_i->now()) : _i->came_of_it; }

}  // namespace kp::desk
