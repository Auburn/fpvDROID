// fpvDROID desktop: the foot of the menu's Signal tab: a Developer options button with the build's version beside it, and
// the rows it shows: the USB check, an IQ capture (how long, whether again and again until stopped), the logs, and the
// folder they are all saved to. The Android app's DevOptions.kt. What they do is app/dev_tools.h's and app/usb_check.h's.
#include <cmath>
#include <iterator>

#include "app/rate_check.h"
#include "app/status_words.h"
#include "app/versions.h"
#include "pages.h"

namespace kp::desk::pages {

using namespace ui;

namespace {
constexpr int kLengths[] = {2, 5, 10};  // s: 2 s at 40 MS/s is 640 MB, 10 s 3.2 GB
constexpr int kPauseS = 2;              // from one capture of a series to the next (DevTools.kt PAUSE_S)
// Both antennas' I and Q, 16 bits each (DevTools.kt captureBytes)
int64_t capture_bytes(int seconds, int msps) { return int64_t{seconds} * msps * 1'000'000 * 8; }

int percent(double share) { return static_cast<int>(std::lround(share * 100)); }

// What has become of the capture; of a series, which one it is.
std::string capture_words(const DevState &d, const std::string &folder) {
  using Capture = DevState::Capture;
  std::string s;
  switch (d.capture) {
    case Capture::Idle: return tr(Txt::dev_capture_detail);
    case Capture::Waiting: s = tr(Txt::dev_capture_waiting); break;
    case Capture::Capturing: s = tr(Txt::dev_capture_progress, {d.done_s, d.total_s}); break;
    case Capture::WritingOut: s = tr(Txt::dev_capture_writing, {percent(d.written)}); break;
    case Capture::Saving:
      s = folder.empty() ? tr(Txt::dev_saving) : tr(Txt::dev_capture_saving, {folder, percent(d.written)});
      break;
    case Capture::Saved:
    case Capture::Failed: s = d.words; break;
  }
  return d.nth > 0 ? tr(Txt::dev_capture_nth, {d.nth, s}) : s;
}

std::string usb_words(const UsbCheckState &u, const std::string &folder) {
  using Kind = UsbCheckState::Kind;
  switch (u.kind) {
    case Kind::Measuring: return tr(Txt::usb_check_progress, {u.msps, u.done_s, RateRun::kSeconds});
    case Kind::Waiting: return tr(Txt::usb_check_waiting, {u.msps});
    case Kind::Saving: return tr(Txt::dev_saving);
    case Kind::Saved:
      if (u.file.empty()) return u.words;
      return u.words + "\n" + (folder.empty() ? u.file : tr(Txt::dev_logs_saved, {u.file, folder}));
    case Kind::Failed: return u.words;
    case Kind::Idle: break;
  }
  return tr(Txt::usb_check_detail);
}

// What the rows come to say while they are at work, with figures as long as they usually are (Says in pages.h).
const std::string kStamp = "20261225-134602";
Says all_captures(const std::string &folder) {
  Says all;
  DevState d;
  d.nth = 1, d.done_s = 1, d.total_s = kLengths[std::size(kLengths) - 1], d.written = 1;
  d.words = tr(Txt::dev_capture_saved, {"rec-" + kStamp + ".zip", size_words(capture_bytes(kLengths[1], 40))}) + ". " +
            tr(Txt::dev_capture_next, {kPauseS});
  using Capture = DevState::Capture;
  for (const Capture c : {Capture::Idle, Capture::Waiting, Capture::Capturing, Capture::WritingOut, Capture::Saving,
                          Capture::Saved})
    d.capture = c, all.details.push_back(capture_words(d, folder));
  for (const Txt t : {Txt::dev_capture_button, Txt::cancel, Txt::dev_capture_stop, Txt::dev_saving,
                      Txt::dev_capture_running})
    all.words.push_back(tr(t));
  return all;
}
Says all_checks(const std::string &folder) {
  Says all;
  const int s = RateRun::kSeconds;
  UsbCheckState u{UsbCheckState::Kind::Idle, 40, s,
                  tr(Txt::usb_check_drops, {40, s, s}) + " " + tr(Txt::usb_check_no_drops, {20, s}) + " " +
                      tr(Txt::usb_check_use_20),
                  "fpvdroid-usb-check-" + kStamp + ".txt"};
  using Kind = UsbCheckState::Kind;
  for (const Kind k : {Kind::Idle, Kind::Measuring, Kind::Waiting, Kind::Saving, Kind::Saved})
    u.kind = k, all.details.push_back(usb_words(u, folder));
  all.words = {tr(Txt::usb_check_start), tr(Txt::dev_capture_stop)};
  return all;
}
}  // namespace

void DevOptions::draw(Context &c, Page &p) {
  const DevState &d = c.state.dev;
  const UsbCheckState &u = c.state.usb_check;
  const std::string &folder = d.folder.empty() ? c.window.files_folder : d.folder;

  // the button, and at the row's other end which build this is, as the logs name it
  p.gap(16);
  const std::string words = tr(_open ? Txt::dev_options_hide : Txt::dev_options);
  std::string version = tr(Txt::app_version, {app_version(), app_commit()});
  if (app_commit().empty()) version.resize(version.size() - std::string_view(kSep).size());
  const Box row = p.take(kPillHeight);
  const float w = pill_width(words), version_w = text_width(version, kSmall);
  if (pill("Developer options", row.left_part(w), words)) _open = !_open;
  if (row.w >= w + dp(12) + version_w) {
    text(row, version, kSmall, skin::kText3, Align::Right);
  } else {
    p.gap(8);
    p.words(version, kSmall, skin::kText3);
  }
  constexpr int kRows = 6;
  if (!p.shows("developer rows", _open, kRows)) return;
  p.gap(12);

  // a capture and the USB check keep out of each other's way: the one loads the computer the other measures
  const bool checking = u.kind == UsbCheckState::Kind::Measuring || u.kind == UsbCheckState::Kind::Waiting;
  p.line();
  if (button(p, tr(Txt::usb_check), usb_words(u, folder), tr(checking ? Txt::dev_capture_stop : Txt::usb_check_start),
               checking || (u.kind != UsbCheckState::Kind::Saving && !d.capturing()), all_checks(folder)))
    c.on.usb_check();
  p.line();
  std::vector<std::string> lengths;
  for (const int s : kLengths) lengths.push_back(tr(Txt::length_s, {s}));
  // (what a series goes by was settled as it began)
  p.choice(tr(Txt::dev_capture_length),
           tr(Txt::dev_capture_length_detail, {size_words(capture_bytes(kLengths[_length], d.msps)), d.msps}), 184,
           lengths, &_length, !d.goes_on);
  p.line();
  p.toggle(tr(Txt::dev_capture_again), tr(Txt::dev_capture_again_detail, {kPauseS}), &_again, !d.goes_on);
  p.line();
  using Capture = DevState::Capture;
  enum class Press { None, Start, Stop } press = Press::Start;
  Txt says = Txt::dev_capture_button;
  if (d.capture == Capture::Waiting) press = Press::Stop, says = Txt::cancel;
  else if (d.goes_on) press = Press::Stop, says = Txt::dev_capture_stop;
  else if (d.capture == Capture::Saving) press = Press::None, says = Txt::dev_saving;
  else if (d.capturing()) press = Press::None, says = Txt::dev_capture_running;
  if (button(p, tr(Txt::dev_capture), capture_words(d, folder), tr(says), press != Press::None && !checking,
             all_captures(folder))) {
    if (press == Press::Stop) c.on.stop_capture();
    else c.on.capture(kLengths[_length], _again);
  }
  p.line();
  if (button(p, tr(Txt::dev_logs), d.saving_logs     ? tr(Txt::dev_saving)
                                  : d.logs.empty() ? tr(Txt::dev_logs_detail)
                                                   : d.logs,
               tr(Txt::save), !d.saving_logs,
             {{tr(Txt::dev_logs_detail), tr(Txt::dev_logs_saved, {"fpvdroid-log-" + kStamp + ".txt", folder})}, {}}))
    c.on.save_logs();
  p.line();
  const std::string &whole = c.window.files_folder.empty() ? folder : c.window.files_folder;
  if (button(p, tr(Txt::dev_files), whole, tr(Txt::dev_open))) c.on.open_dev_folder();
}

}  // namespace kp::desk::pages
