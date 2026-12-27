// When the USB data last stopped for a picture or longer (app/usb_stops.h): which stops are told of, how long they are said
// to have been, and that those that the user or the app asked for are not. Against a stream that comes by the clock.
#include "app/usb_stops.h"

#include <ctime>
#include <random>

#include "app/status_words.h"
#include "app/text.h"
#include "fake_engine.h"

using namespace kp::desk;

namespace {
// The radio's counts of a stream whose blocks come evenly, but for the stops in it.
class Stream {
public:
  explicit Stream(double msps = 40) {
    st.watch_msps = msps, st.watch_hz = 5760e6, st.usb3 = true, st.banks = 0;
  }
  RadioStatus st;
  int64_t now = 1'000'000;
  double loses_a_second = 0;  // blocks, all the time

  void on(int64_t ms, bool stopped = false) {
    now += ms;
    (stopped ? _missing : _came) += static_cast<double>(ms) / 8.192 * st.watch_msps;
    _lost += loses_a_second * static_cast<double>(ms) / 1000;
    st.banks = static_cast<int64_t>(_came - _lost);
    count();
  }
  // The host is away for so long: the stream counts what it lost once blocks come again, but where it has to start anew.
  void stop(int64_t ms, bool starts_anew = false) {
    on(ms, true);
    if (starts_anew) st.restarts++, _missing = 0;
  }

private:
  void count() {
    if (_missing > 0 && static_cast<int64_t>(_came) > _came_then) _lost_whole += _missing, _missing = 0;
    _came_then = static_cast<int64_t>(_came);
    st.stream_dropped = static_cast<int64_t>(_lost + _lost_whole);
  }
  double _came = 0, _lost = 0, _lost_whole = 0, _missing = 0;
  int64_t _came_then = 0;
};

// The polls of the app: every 250 ms, and now and then one soon after another.
class Polls {
public:
  explicit Polls(Stream &s, unsigned seed = 1) : _s(s), _rng(seed) { poll(); }
  std::vector<UsbStops::Stop> told;
  UsbStops stops;
  void on(int64_t ms) { step(ms, false); }
  void stop(int64_t ms, bool starts_anew = false) {
    const int64_t from = _s.now;
    while (_s.now < from + ms) step(std::min<int64_t>(from + ms - _s.now, 5), true);
    if (starts_anew) _s.stop(0, true);
  }
  void stop_without_a_poll(int64_t ms) { _s.stop(ms), _next = _s.now; }

private:
  void step(int64_t ms, bool stopped) {
    for (const int64_t end = _s.now + ms; _s.now < end;) {
      const int64_t to = std::min(end, _next);
      stopped ? _s.stop(to - _s.now) : _s.on(to - _s.now);
      if (_s.now >= _next) poll();
    }
  }
  void poll() {
    // (the status is read a little before or after the clock is, a busy computer's a good deal)
    if (const auto s = stops.update(_s.st, _s.now + std::uniform_int_distribution<int64_t>(0, 8)(_rng))) told.push_back(*s);
    _next = _s.now + (_rng() % 5 ? 250 : 40);
  }
  Stream &_s;
  std::mt19937 _rng;
  int64_t _next = 0;
};

void a_stop_is_told_of_once_with_its_time_and_length() {
  int n = 0;
  for (const double msps : {40., 20., 5.})
    for (const bool anew : {false, true})
      for (const int64_t ms : {45, 60, 100, 300, 700, 1500, 3000, 5200, 9400, 15'000})
        for (int64_t at = 0; at < 260; at += 37) {
          Stream s(msps);
          Polls p(s, static_cast<unsigned>(n++));
          p.on(5000 + at);
          const int64_t began = s.now;
          p.stop(ms, anew);
          p.on(5000);
          SAME(p.told.size(), size_t{1});
          if (p.told.empty()) continue;
          NEAR(p.told[0].ms, static_cast<double>(ms), 12);
          NEAR(static_cast<double>(p.told[0].at_ms - began), -125, 175);  // (as near as the polls are)
          SAME(p.told[0].restarts, anew ? 1 : 0);
        }
}

// The whole app stood still, and nobody asked the radio meanwhile.
void one_with_no_poll_in_it_is_told_of_too() {
  for (const int64_t ms : {300, 4500, 6500, 9500}) {
    Stream s;
    Polls p(s);
    p.on(5000);
    p.stop_without_a_poll(ms);
    p.on(5000);
    SAME(p.told.size(), size_t{1});
    if (!p.told.empty()) NEAR(p.told[0].ms, static_cast<double>(ms), 12);
  }
}

void a_shorter_one_is_not() {
  for (unsigned n = 0; n < 40; n++) {
    Stream s;
    Polls p(s, n);
    p.on(5000 + n * 7);
    for (int i = 0; i < 20; i++) p.stop(30), p.on(4000 + n);
    CHECK(p.told.empty());
  }
}

// MEASURED on a PC: 21 pauses of 1 to 37 ms within 1.5 s, 0.39 s in all.
void a_spell_of_pauses_is_one() {
  Stream s;
  Polls p(s);
  p.on(5000);
  for (int i = 0; i < 21; i++) p.stop(i % 7 == 0 ? 37 : 16), p.on(50);
  p.on(3000);
  SAME(p.told.size(), size_t{1});
  if (!p.told.empty()) NEAR(p.told[0].ms, 21 * 16 + 3 * 21, 40);
}

// Nor are losses that go on: few in every second, or so many that the rate does not hold (UsbLoss, or Auto, says that).
void a_loss_that_goes_on_is_none() {
  for (const double a_second : {3., 60., 200., 700., 2500., 4500.}) {
    Stream s;
    Polls p(s);
    p.on(5000);
    s.loses_a_second = a_second;
    p.on(120'000);
    s.loses_a_second = 0;
    p.on(10'000);
    CHECK(p.told.empty());
  }
  for (const double a_second : {600., 2500., 4000.}) {  // ... if only for ten seconds, or twenty
    Stream s;
    Polls p(s);
    p.on(5000);
    s.loses_a_second = a_second;
    p.on(a_second > 3000 ? 20'000 : 10'000);
    s.loses_a_second = 0;
    p.on(10'000);
    CHECK(p.told.empty());
  }
  Stream s;  // a pause in every second
  Polls p(s);
  p.on(5000);
  for (int i = 0; i < 60; i++) p.on(700), p.stop(60);
  p.on(5000);
  CHECK(p.told.empty());
}

void what_was_asked_for_is_none() {
  Stream s;
  Polls p(s);
  p.on(5000);
  p.stops.begin();  // a new setting: the radio is tuned again
  p.on(20), p.stop(400), p.on(5000);
  CHECK(p.told.empty());
  s.st.watch_hz = 5800e6;  // another channel
  p.stop(300), p.on(5000);
  CHECK(p.told.empty());
  s.st.watch_msps = 20;  // Auto goes to 20
  p.stop(300), p.on(5000);
  CHECK(p.told.empty());
  Stream anew;  // the adapter is opened anew: the counts begin again
  s.st.banks = 0;
  Polls q(anew);
  q.stops = p.stops;
  q.stop(500), q.on(5000);
  CHECK(q.told.empty());
  q.stop(100), q.on(3000);  // ... and after that they count
  SAME(q.told.size(), size_t{1});
}

void a_computer_that_slept_is_none() {
  Stream s;
  Polls p(s);
  p.on(5000);
  s.now += 3'600'000;
  p.on(5000);
  CHECK(p.told.empty());
}

// ---- in the session ----
// Blocks come by the bench's clock, less those of the stops that the test makes.
struct Real {
  Bench b;
  explicit Real(bool hdzero = false) {
    b.channel(hdzero ? 5769 : 5760, hdzero ? 'R' : 'F', hdzero);
    b.engine.locked = true;
    b.engine.freeze_banks = true;  // (its own way of counting)
    b.engine.in_status = [this] {
      if (!b.engine.is_open || b.system.bus.empty() || _stopped) return;
      b.engine.banks = static_cast<int64_t>(static_cast<double>(b.system.now - _from - _missing) / 8.192 * b.engine.msps);
    };
    b.run();
    b.pass(5000);
  }
  void stop(int64_t ms, int64_t step = 10) {
    _stopped = true;
    b.pass(ms, step);
    _stopped = false;
    _missing += ms;
    b.engine.stream_dropped += static_cast<int64_t>(static_cast<double>(ms) / 8.192 * b.engine.msps);
  }

private:
  int64_t _from = b.system.now, _missing = 0;
  bool _stopped = false;
};

void the_session_says_it_on_the_signal_tab_and_in_the_log() {
  for (const bool hdzero : {false, true}) {
    Real r(hdzero);
    Bench &b = r.b;
    SAME(b.state().usb_stop, "");
    const AppState before = b.state();
    r.stop(310);
    const std::time_t was = std::time(nullptr);
    b.pass(2000);
    std::string words = b.state().usb_stop;
    CHECK(words.starts_with("USB data stopped for 0.3 s at "));
    // (the bench's clock is moved by hand: by the real one, it was some 2 s before now)
    std::tm t{};
#ifdef _WIN32
    localtime_s(&t, &was);
#else
    localtime_r(&was, &t);
#endif
    int h = 0, m = 0, s = 0;
    SAME(std::sscanf(words.c_str(), "USB data stopped for 0.3 s at %2d:%2d:%2d", &h, &m, &s), 3);
    const int ago = ((t.tm_hour - h) * 3600 + (t.tm_min - m) * 60 + (t.tm_sec - s) + 86400) % 86400;
    CHECK(ago <= 4);
    SAME(b.engine.said("USB data stopped"), 1);
    // nothing else has changed: no other words, no notice, no colour
    AppState after = b.state();
    CHECK(after.notices == before.notices && after.detail == before.detail && after.tone == before.tone);
    CHECK(!after.info->usb_loses);

    // one of 7 s, in which the whole app stood still
    r.stop(7000, 7000);
    b.pass(2000);
    words = b.state().usb_stop;
    CHECK(words.starts_with("USB data stopped for 7.0 s at "));
    SAME(b.engine.said("USB data stopped"), 2);
    SAME(b.link(), LinkState::Running);

    // it stays, over a scan and with the adapter away, until the next one
    b.act([](Actions &a) { a.scan(); });
    b.pass(1000);
    b.engine.finish_scan({{hdzero ? 5769. : 5760., "", 20, "NTSC", hdzero}});
    b.pass(3000);
    SAME(b.state().usb_stop, words);
    b.unplug(at_usb3());
    b.pass(1000);
    SAME(b.link(), LinkState::NoAdapter);
    SAME(b.state().usb_stop, words);
    SAME(b.engine.said("USB data stopped"), 2);
  }
}

void what_a_setting_or_a_scan_costs_is_not_said() {
  Real r;
  Bench &b = r.b;
  const auto quiet = [&](const char *what) {
    b.pass(4000);
    if (!b.state().usb_stop.empty()) std::fprintf(stderr, "%s: %s\n", what, b.state().usb_stop.c_str()), g_failed++;
  };
  b.settings.update([](Settings &s) { s.offset_tune = !s.offset_tune; });
  b.act([](Actions &a) { a.signal(); });
  CHECK(b.engine.last("watch").ends_with("again"));
  r.stop(300);
  quiet("a setting");
  b.channel(5800, 'F');
  b.act([](Actions &a) { a.tune(); });
  r.stop(300);
  quiet("another channel");
  b.act([](Actions &a) { a.scan(); });
  r.stop(500);
  b.pass(1000);
  b.engine.finish_scan({{5800, "F4", 20}});
  r.stop(300);
  quiet("a scan");
  b.act([](Actions &a) { a.sweep(true); });
  b.pass(1000);
  b.act([](Actions &a) { a.sweep(false); });
  r.stop(300);
  quiet("a sweep");
  b.engine.stopped = "wedged";  // the adapter is opened again
  b.pass(500);
  r.stop(3000);
  quiet("a reopening");
  SAME(b.link(), LinkState::Running);
  SAME(b.engine.said("USB data stopped"), 0);
  r.stop(300);  // (it does look)
  b.pass(3000);
  SAME(b.engine.said("USB data stopped"), 1);
}

void the_words() {
  CHECK(usb_stop_words(40, 0).starts_with("USB data stopped for 0.04 s at "));
  CHECK(usb_stop_words(94, 0).starts_with("USB data stopped for 0.09 s at "));
  CHECK(usb_stop_words(96, 0).starts_with("USB data stopped for 0.1 s at "));
  CHECK(usb_stop_words(3140, 0).starts_with("USB data stopped for 3.1 s at "));
}
}  // namespace

int main() {
  a_stop_is_told_of_once_with_its_time_and_length();
  one_with_no_poll_in_it_is_told_of_too();
  a_shorter_one_is_not();
  a_spell_of_pauses_is_one();
  a_loss_that_goes_on_is_none();
  what_was_asked_for_is_none();
  a_computer_that_slept_is_none();
  the_session_says_it_on_the_signal_tab_and_in_the_log();
  what_a_setting_or_a_scan_costs_is_not_said();
  the_words();
  return done("usb_stops_tests");
}
