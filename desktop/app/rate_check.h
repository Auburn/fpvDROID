// fpvDROID desktop: the USB check of the Signal tab's Developer options, its arithmetic and its verdict: how the USB
// link does with one sample rate for a minute, what the figures of both rates say in plain words, and the table of its
// report. The Android app's RateCheck.kt, UsbVerdict.kt and UsbReport.kt's table. Times are ms of any one clock that
// only goes forward.
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "radio_status.h"
#include "state.h"

namespace kp::desk {

// The rates it tries, in order: the radio's number for each (Engine::stream_test), and its MS/s.
struct CheckedRate {
  int sel, msps;
};
inline constexpr CheckedRate kCheckedRates[] = {{1, 40}, {2, 20}};

// How one sample rate did, by what the radio last said of each of the `parts` it was measured in, one without a block
// too.
struct RateCheck {
  int msps = 0;
  std::vector<RadioStatus::Test> parts;
  double seconds = 0;  // how long it was measured for; 0: no block came
  int reopens = 0;     // how often the adapter was opened again
  int freezes = 0;     // how often the stream ended for good though the adapter was there: held against the rate ...
  int breaks = 0;      // ... and how often the adapter was gone (unplugged, or no answer from it): not held against it

  // A rate has to have streamed for so long to be called good (s): Auto's rule is not asked in the first 10.
  static constexpr double kEnoughS = 30;
  // The most of the blocks a steady link may lose (a third of a second in a minute), and have old samples in.
  static constexpr double kMostLost = 0.005, kMostStale = 0.05;
  // Losses up to here hardly show: a few blocks a second at 40 MS/s, each some three lines of one picture. Usual on a PC.
  // But not so many at one go that the picture stands still: for as long as one takes (ms, PAL's).
  static constexpr double kSmallLoss = 0.001;
  static constexpr double kOnePictureMs = 40;

  double away_s() const;         // seconds of it with no block and no radio to say so
  int64_t expected() const;      // blocks
  int64_t lost() const;          // ... that did not come, or came without their samples
  int said_seconds() const;      // the seconds as said to the user ...
  int bad_seconds() const;       // ... and in how many of them something was lost
  int64_t stale() const;
  double share() const;          // lost while it streamed, but for what resets of the port cost: 0..1
  double longest_loss_ms() const;  // the longest that can have been lost at one go: the longest wait, or all of it
  bool late() const;             // too many of its blocks had old samples in: the USB sends them too slowly
  bool computer_slow() const;    // the link brought them, but the app was too slow for so many of its blocks
  bool tried() const;            // the radio got to this rate
  std::optional<double> auto_leaves_s() const;  // when Auto would have left this rate; none: it would not
  // The link does not carry this rate: Auto would have left it, the stream ended, or more was lost than it should. Not
  // judged by what says nothing of the rate: the adapter gone, or its port reset.
  bool fails() const;
  bool carries() const;          // ... or it does: for long enough to tell

private:
  int64_t sum(int64_t RadioStatus::Test::*figure) const;
};

// One rate being measured, since begun_ms: the radio's stream test of kSeconds, in as many parts as the adapter is
// opened for it. The time runs from the first block on, whatever happens to the adapter: what does not come meanwhile
// is lost.
class RateRun {
public:
  static constexpr int kSeconds = 60;
  static constexpr int64_t kNoDataMs = 30'000;  // a rate with no block at all is over after this ...
  // ... unless a first block may be near: so long after the radio was put on the test, or while it is being opened.
  static constexpr int64_t kFirstBlockMs = 5'000, kOpenMs = 15'000;
  static constexpr int kLateS = 5;  // how much longer than kSeconds the radio's own clock is waited for

  RateRun(int msps, int64_t begun_ms) : _msps(msps), _begun(begun_ms) {}

  // The radio is up, and with `again` was opened anew for it: how many seconds of the test it is to be put on, for what
  // is left. None: nothing is.
  std::optional<double> stream(int64_t now_ms, bool again);
  void note(const RadioStatus &st, int64_t now_ms);
  // There is no radio for now: the adapter was unplugged or no longer answered, or the stream ended for good.
  void lost(bool unplugged);
  // Its time is up, or no block has come for so long and none is near (opening: the radio is just being opened).
  bool over(int64_t now_ms, bool opening) const;
  bool said() const;  // the radio has said something of it
  UsbCheckState state(int64_t now_ms) const;
  RateCheck result(int64_t now_ms) const;  // what came of it, measured until then

private:
  // The radio on the rate's test since `at`, and what it last said of it.
  struct Part {
    int64_t at = 0;
    std::optional<RadioStatus::Test> said;
    bool no_answer = false;  // the radio last said the adapter no longer answers
  };
  bool in_one_part() const;  // what came did so in one go
  double elapsed_s(int64_t now_ms) const { return _first ? static_cast<double>(now_ms - *_first) / 1000 : 0; }

  int _msps;
  int64_t _begun;
  std::vector<Part> _parts;
  bool _on = false;               // the last part is under way; else the adapter is away, or being opened
  std::optional<int64_t> _first;  // the first block
  int _reopens = 0, _freezes = 0, _breaks = 0;
};

// What a check says in plain words: how each of the rates did (those begun, of kCheckedRates), then what to do.
// combine: both antennas were combined; link: what is wrong with the link as it ends, in words ("": nothing).
std::string usb_verdict(const std::vector<RateCheck> &rates, bool combine = false, const std::string &link = "");

// The rates' figures side by side, for the report: a line for each figure and a column a rate. In English whatever the
// app's language is: whoever gets the report is to read it.
std::vector<std::string> usb_report_table(const std::vector<RateCheck> &rates);

}  // namespace kp::desk
