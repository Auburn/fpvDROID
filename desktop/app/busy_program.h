// fpvDROID desktop: the other program that keeps the processor busy while the computer can't keep up with the watch
// (KeepingUp): the message then says so in place of its usual advice. That is no guess at a cause: what it says of the program
// is so, and it says it only of a processor that is nearly full.
//
// What it says holds still: the same program and the same number, until something else has been so for two answers in a row.
// Another program that takes about as much is nothing else: of two alike the first one named stays.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <utility>

#include "ports.h"
#include "watch_figures.h"

namespace kp::desk {

class BusyProgram {
public:
  static constexpr double kFull = 0.80, kMuch = 0.25;  // the whole processor at least so busy, with so much for the program
  static constexpr double kStillFull = 0.70;           // ... and so busy still, once it is said
  static constexpr int kAboutAsMuch = 10;              // the number said is right within so many per cent
  static constexpr int64_t kFirstMs = 1500, kEveryMs = 4000;  // from the first look to the first answer, and between two
  // How often the system looks in between. MEASURED on Windows, where a look takes 7 ms, with a compiler that has a process of
  // 1, 2 or 4 s for each file: so much of what it took is counted, 0.7 to 0.9, and by looks 4 s apart 0.13 to 0.5.
  static constexpr int64_t kLookMs = 500;
  static constexpr int64_t kForgetMs = 10'000;

  struct Named {
    std::string program;
    int percent = 0;  // of the whole processor
    bool operator==(const Named &) const = default;
  };

  // Whether the message is up, or may be about to come: a thread is so full that its figure is amber.
  static bool wanted(bool behind, double load) { return behind || load * 100 >= levels::kLoadLow; }
  // What the system is to do now (SystemPorts::processor_use), after which said() is to be called.
  enum class Ask { Nothing, Look, Answer };
  Ask due(bool wanted, int64_t now_ms) {
    if (!wanted) _named.reset(), _others = 0;  // (the message has gone: that program may have ended when it comes again)
    if (!wanted || _asking != Ask::Nothing) return Ask::Nothing;
    if (now_ms - _wanted_at > kForgetMs) *this = BusyProgram();
    _wanted_at = now_ms;
    if (now_ms >= _answer_at) _asking = Ask::Answer;
    else if (now_ms >= _look_at) _asking = Ask::Look;
    return _asking;
  }
  void said(const ProcessorUse &use, int64_t now_ms) {
    _look_at = now_ms + kLookMs;
    if (std::exchange(_asking, Ask::Nothing) != Ask::Answer) return;
    _answer_at = now_ms + (_answered ? kEveryMs : kFirstMs);
    if (!std::exchange(_answered, true)) return;  // (it is for the time since the last answer, whenever that was)
    const auto percent_of = [](const ProcessorUse::Program &p) { return static_cast<int>(std::lround(p.share * 100)); };
    const ProcessorUse::Program busiest = use.programs.empty() ? ProcessorUse::Program() : use.programs.front();
    if (_named) {
      int its = 0;
      for (const auto &p : use.programs)
        if (p.name == _named->program) its = std::max(its, percent_of(p));
      const bool as_said = use.whole >= kStillFull && std::abs(its - _named->percent) < kAboutAsMuch &&
                           percent_of(busiest) - its < kAboutAsMuch;
      _others = as_said ? 0 : _others + 1;
      if (_others < 2) return;
    }
    _named.reset(), _others = 0;
    if (use.whole >= kFull && busiest.share >= kMuch && !busiest.name.empty()) _named = {busiest.name, percent_of(busiest)};
  }
  const std::optional<Named> &named() const { return _named; }

private:
  std::optional<Named> _named;
  int _others = 0;  // answers in a row that say something else
  Ask _asking = Ask::Nothing;
  bool _answered = false;
  int64_t _wanted_at = 0, _look_at = 0, _answer_at = 0;
};

}  // namespace kp::desk
