// The other program that the message "can't keep up" names (app/busy_program.h): when it does, what it says, that it holds
// still, when the system is asked, and what of it gets into the log.
#include "app/busy_program.h"

#include <algorithm>
#include <random>

#include "app/status_words.h"
#include "app/text.h"
#include "fake_engine.h"

using namespace kp::desk;

namespace {
const std::string kUsual = tr(Txt::overload_advice);
std::string by(const std::string &program, int percent) { return tr(Txt::overload_by, {program, percent}); }

// A watch that does not keep up for as long as `behind` is set, with the processor as the test says it is.
struct Slow {
  Bench b;
  Slow() {
    b.run();
    b.pass(6000);
  }
  void behind(bool yes) { b.engine.dsp_load = yes ? 0.99 : 0.3; }
  std::string words() { return b.state().detail; }
  // Each other thing that the status says within so long
  std::vector<std::string> all(int64_t ms, const std::function<void()> &at_each = {}) {
    std::vector<std::string> said;
    for (const int64_t end = b.system.now + ms; b.system.now < end; b.pass(250)) {
      if (at_each) at_each();
      if (said.empty() || said.back() != words()) said.push_back(words());
    }
    return said;
  }
};

void it_is_named_with_its_share() {
  Slow s;
  s.b.system.use = {0.97, {{"ffmpeg", 0.62}}};
  s.b.pass(10'000);
  SAME(s.b.system.asked_use.size(), size_t{0});  // (not while the computer keeps up)
  s.behind(true);
  SAME(s.all(30'000), (std::vector<std::string>{tr(Txt::status_looking), kUsual, by("ffmpeg", 62)}));
  SAME(s.words(), "The computer can't keep up: ffmpeg is using 62% of the processor.");
  CHECK(s.b.state().tone == Tone::Warn && s.b.state().say_over_picture());
  CHECK(s.b.state().stats.starts_with(s.words() + "\nUSB 3"));  // (and nothing more on the Signal tab)
  // from the first moment within two seconds, and then every few
  const std::vector<int64_t> &at = s.b.system.asked_use;
  CHECK(at.size() >= 7 && at.size() <= 9 && at[1] - at[0] <= 1750);
  for (size_t i = 2; i < at.size(); i++) CHECK(at[i] - at[i - 1] >= BusyProgram::kEveryMs);
  // ... with looks in between, for those programs that are not there for long
  const std::vector<int64_t> &looks = s.b.system.looks;
  std::vector<int64_t> both = at;
  both.insert(both.end(), looks.begin(), looks.end());
  std::sort(both.begin(), both.end());
  CHECK(both.size() <= 60);
  for (size_t i = 1; i < both.size(); i++)
    CHECK(both[i] - both[i - 1] <= BusyProgram::kLookMs + 250);
  s.behind(false);
  s.b.pass(KeepingUp::kHoldMs + 500);
  SAME(s.words(), tr(Txt::status_looking));
  const size_t asked = at.size(), looked = looks.size();
  s.b.pass(60'000);
  SAME(at.size(), asked);
  SAME(looks.size(), looked);
}

// While a thread is nearly full the system is asked already, so that the message comes with the name.
void it_may_be_known_before_the_message_comes() {
  Slow s;
  s.b.system.use = {0.9, {{"Blender", 0.4}}};
  s.b.engine.dsp_load = 0.9;
  SAME(s.all(10'000), (std::vector<std::string>{tr(Txt::status_looking)}));
  SAME(s.b.engine.said("Blender"), 0);  // (only what the screen has had gets into the log)
  s.behind(true);
  SAME(s.all(10'000), (std::vector<std::string>{tr(Txt::status_looking), by("Blender", 40)}));
}

void else_the_words_stay_as_they_were() {
  for (const ProcessorUse &use : {ProcessorUse{0.79, {{"ffmpeg", 0.62}}}, ProcessorUse{0.97, {{"ffmpeg", 0.24}}},
                                  ProcessorUse{1, {{"", 0.9}}}, ProcessorUse{}}) {
    Slow s;
    s.b.system.use = use;
    s.behind(true);
    SAME(s.all(30'000), (std::vector<std::string>{tr(Txt::status_looking), kUsual}));
    SAME(s.b.engine.said("ffmpeg"), 0);
  }
  for (const bool named : {false, true}) {  // HDZero's own words
    Bench b;
    b.channel(5769, 'R', true);
    b.run();
    b.system.use = {0.85, {{"ffmpeg", named ? 0.25 : 0.2}}};
    b.engine.dsp_load = 0.99;
    b.pass(10'000);
    SAME(b.state().detail, named ? by("ffmpeg", 25) : tr(Txt::hdzero_overload_advice));
  }
}

void it_holds_still() {
  std::mt19937 rng(5);
  Slow s;
  s.behind(true);
  // its share goes up and down by some per cent, and the processor's load around the limit
  const auto jitter = [&] {
    std::uniform_real_distribution<> whole(0.74, 0.99), share(0.45, 0.53);
    s.b.system.use = {whole(rng), {{"ffmpeg", share(rng)}}};
  };
  jitter();
  s.b.system.use.whole = 0.9;
  s.b.pass(4000);
  const auto said = s.all(3'600'000, jitter);
  std::printf("  an hour near the limit: %zu\n", said.size());
  SAME(said.size(), size_t{1});
  // another program is on top for one answer: nothing changes; for two: that one is said
  s.b.system.use = {0.95, {{"chrome", 0.55}}};
  s.b.pass(BusyProgram::kEveryMs);
  const std::string was = said.back();
  SAME(s.words(), was);
  s.b.system.use = {0.95, {{"ffmpeg", 0.5}}};
  s.b.pass(BusyProgram::kEveryMs * 3);
  SAME(s.words(), was);
  s.b.system.use = {0.95, {{"chrome", 0.55}}};
  SAME(s.all(20'000), (std::vector<std::string>{was, by("chrome", 55)}));
  // the same one takes far more, then it ends: the usual advice
  s.b.system.use = {1, {{"chrome", 0.8}}};
  SAME(s.all(20'000), (std::vector<std::string>{by("chrome", 55), by("chrome", 80)}));
  s.b.system.use = {0.4, {{"explorer", 0.02}}};
  SAME(s.all(20'000), (std::vector<std::string>{by("chrome", 80), kUsual}));
}

// Two that take about as much each: the first one named stays, and the words with it.
void of_two_alike_it_goes_on_naming_the_first() {
  const std::string first = "Google Chrome", second = "OBS Studio";
  struct Shares {
    double first, second, noise;
    size_t words;  // how many there are in an hour, at the most
  };
  for (const Shares &x : {Shares{0.35, 0.35, 0.02, 1}, {0.36, 0.34, 0.02, 1}, {0.40, 0.35, 0.03, 5}, {0.30, 0.27, 0.03, 5}}) {
    std::mt19937 rng(4);
    std::normal_distribution<> noise(0, x.noise);
    Slow s;
    size_t answered = 0;
    const auto draw = [&] {
      if (s.b.system.asked_use.size() == answered) return;
      answered = s.b.system.asked_use.size();
      const double a = x.first + noise(rng), b = x.second + noise(rng);
      if (a > b) s.b.system.use = {0.97, {{first, a}, {second, b}}};
      else s.b.system.use = {0.97, {{second, b}, {first, a}}};
    };
    s.behind(true);
    s.all(10'000, draw);
    const auto said = s.all(3'600'000, draw);
    std::printf("  two at %.0f and %.0f %%, an hour: %zu\n", x.first * 100, x.second * 100, said.size());
    CHECK(said.size() <= x.words && said.front() != kUsual);
  }
  Slow s;
  s.behind(true);
  s.b.system.use = {0.97, {{first, 0.35}, {second, 0.30}}};
  s.b.pass(10'000);
  // the other one takes far more: that one, though the first has as much as it had
  s.b.system.use = {0.97, {{second, 0.50}, {first, 0.35}}};
  SAME(s.all(20'000), (std::vector<std::string>{by(first, 35), by(second, 50)}));
  // that is closed, and the first has as much as it had: it is not named for what is over
  s.b.system.use = {0.97, {{first, 0.42}}};
  SAME(s.all(20'000), (std::vector<std::string>{by(second, 50), by(first, 42)}));
}

void a_name_is_in_the_log_once_for_each_time_it_is_said() {
  Slow s;
  s.b.system.use = {0.95, {{"ffmpeg", 0.6}}};
  s.behind(true);
  s.b.pass(60'000);
  SAME(s.b.engine.said("ffmpeg"), 1);
  SAME(s.b.engine.said(by("ffmpeg", 60)), 1);
  s.behind(false);
  s.b.pass(60'000);
  s.b.system.use = {0.95, {{"Google Chrome", 0.3}}};  // another time, another program: the old one is not said again
  s.behind(true);
  SAME(s.all(10'000), (std::vector<std::string>{tr(Txt::status_looking), kUsual, by("Google Chrome", 30)}));
  SAME(s.b.engine.said("ffmpeg"), 1);
  // the message goes, and that program ends. Soon after the message is there again, for another reason: the name is not
  s.behind(false);
  s.b.pass(KeepingUp::kHoldMs + 500);
  s.b.system.use = {0.6, {{"explorer", 0.02}}};
  s.b.pass(1000);
  s.behind(true);
  SAME(s.all(10'000), (std::vector<std::string>{tr(Txt::status_looking), kUsual}));
  SAME(s.b.engine.said("Google Chrome"), 1);
  // the VTX is in a mode that is not decoded: that is what is said, and no name
  Bench b;
  b.channel(5769, 'R', true);
  b.engine.hdz_undecoded = "1080p24";
  b.run();
  b.system.use = {0.95, {{"ffmpeg", 0.6}}};
  b.engine.dsp_load = 0.99;
  b.pass(20'000);
  SAME(b.engine.said("ffmpeg"), 0);
}

// The system takes its time over the answer: nothing waits for it, and it is not asked twice.
void a_slow_answer_holds_nothing_up() {
  Slow s;
  s.b.system.use = {0.95, {{"ffmpeg", 0.6}}};
  s.b.asks.held = true;
  s.behind(true);
  const int before = s.b.engine.statuses;
  SAME(s.all(20'000), (std::vector<std::string>{tr(Txt::status_looking), kUsual}));
  CHECK(s.b.engine.statuses - before >= 75);
  SAME(s.b.asks.waiting(), size_t{1});
  s.b.asks.held = false;
  s.b.pass(10'000);
  SAME(s.words(), by("ffmpeg", 60));
}
}  // namespace

int main() {
  it_is_named_with_its_share();
  it_may_be_known_before_the_message_comes();
  else_the_words_stay_as_they_were();
  it_holds_still();
  of_two_alike_it_goes_on_naming_the_first();
  a_name_is_in_the_log_once_for_each_time_it_is_said();
  a_slow_answer_holds_nothing_up();
  return done("busy_program_tests");
}
