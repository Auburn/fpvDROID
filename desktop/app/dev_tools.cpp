// fpvDROID desktop: IQ captures and the logs, saved. See dev_tools.h.
//
// A capture is the radio's own recording (Engine::record_iq, native/radio/recording.h): the watched channel's samples of
// both antennas as they come off the adapter, packed as they come, in NAME.pk48, NAME.json and NAME.seq. It is written
// into the folder it is for; poll() follows it there, whatever the adapter is doing, and once it has ended the worker
// makes NAME.zip of the three and the logs, and deletes them. What cannot be made into a zip is left as it is: kp_replay
// reads the three files as they are. So is one the app was closed in the middle of, which the next start makes into its
// zip (finish_left()).
//
// The folder is the system's to name, and may be on a network that takes its time: it is only asked for, and looked
// into, on a worker.
#include "dev_tools.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <iterator>
#include <set>
#include <utility>
#include <vector>

#include "json.h"
#include "radio_status.h"
#include "status_words.h"
#include "text.h"
#include "versions.h"
#include "zip.h"

namespace kp::desk {

namespace fs = std::filesystem;

namespace {
constexpr int kPauseS = 2;                   // from one capture of a series being saved to the next
constexpr int64_t kSpareBytes = 200'000'000;  // room left on the disk, whatever a capture takes
constexpr int kUsb2Msps = 5;                 // the one rate a USB 2 link carries (native/radio's kFoldedSel)
// The most of a log that goes with a report, from its end: days of one. Two of them stay under the 25 MB that GitHub
// takes as an attachment.
constexpr std::streamoff kLogBytes = 8 << 20;

// The most a capture can take: the adapter's words, 8 bytes an instant for the two antennas, before they are packed.
int64_t capture_bytes(double seconds, int msps) { return static_cast<int64_t>(seconds * msps * 1e6) * 8; }

std::string utf8(const fs::path &p) {
  const std::u8string s = p.u8string();
  return {s.begin(), s.end()};
}
std::string beside(const std::string &folder, const std::string &name) {
  return utf8(file_path(folder) / file_path(name));
}

std::string time_words(const char *format) {
  const std::time_t now = std::time(nullptr);
  std::tm t{};
#ifdef _WIN32
  localtime_s(&t, &now);
#else
  localtime_r(&now, &t);
#endif
  std::array<char, 64> s{};
  std::strftime(s.data(), s.size(), format, &t);
  return s.data();
}

// The user's own folder ("C:\Users\Name"); "": not known.
std::string home_folder() {
#ifdef _WIN32
  const wchar_t *home = _wgetenv(L"USERPROFILE");
#else
  const char *home = std::getenv("HOME");
#endif
  return home && *home ? utf8(fs::path(home)) : "";
}

void replace_all(std::string &text, const std::string &what, const std::string &with) {
  std::string out;
  size_t from = 0;
  for (size_t at; (at = text.find(what, from)) != std::string::npos; from = at + what.size())
    out.append(text, from, at - from).append(with);
  if (from > 0) text = out.append(text, from);
}

// The user's folder in the paths of a text that is to be sent to others: "~", as most have their name in it.
void hide_home(std::string &text, const std::string &home) {
  if (home.size() < 4) return;  // ("/", "C:\")
  replace_all(text, home + "/", "~/");
#ifdef _WIN32
  std::string other = home, quoted = home;
  std::replace(other.begin(), other.end(), '\\', '/');
  replace_all(quoted, "\\", "\\\\");
  replace_all(text, quoted + "\\\\", "~\\\\");  // (in JSON)
  replace_all(text, home + "\\", "~\\");
  replace_all(text, other + "/", "~/");
#endif
}

// "channel_mhz=5760, band=F, ...": by the names they are kept by.
std::string settings_words(const Settings &s) {
  std::string words;
  const auto kept = Json::parse(to_text(s));
  if (kept)
    for (const auto &[key, value] : kept->members())
      words += (words.empty() ? "" : ", ") + key + "=" + (value.is(Json::Kind::String) ? value.str() : value.text());
  return words;
}

// The end of a log, from a line's beginning.
std::string end_of(const std::string &file) {
  std::ifstream in(file_path(file), std::ios::binary | std::ios::ate);
  if (!in) return "(none)\n";
  const std::streamoff size = in.tellg(), skip = std::max<std::streamoff>(0, size - kLogBytes);
  std::string text(static_cast<size_t>(size - skip), '\0');
  in.seekg(skip);
  in.read(text.data(), static_cast<std::streamsize>(text.size()));
  text.resize(static_cast<size_t>(in.gcount()));  // (another run may have begun it anew meanwhile)
  std::erase(text, '\r');  // (Windows writes it as a text file)
  if (skip > 0) {
    const std::string out = "(the first " + std::to_string((skip + 500'000) / 1'000'000) + " MB left out)\n";
    text.replace(0, text.find('\n') + 1, out);
  }
  if (!text.empty() && text.back() != '\n') text += '\n';
  return text;
}

// The share of a capture's blocks that the radio left out, in percent, from its .json: 1 at least where any were.
int left_out_percent(const Json &meta) {
  const int64_t left = meta["left_out"].whole();
  if (left <= 0) return 0;
  const int64_t bank = std::max<int64_t>(1, meta["bank_samples"].whole());
  const int64_t kept = (meta["samples"].whole() + bank - 1) / bank;
  const double share = static_cast<double>(left) / static_cast<double>(kept + left);
  return std::max(1, static_cast<int>(std::lround(100 * share)));
}

// A capture being made into its zip, shared with the worker's job.
struct Save {
  std::string name, prefix;
  Settings settings;
  SystemPorts system;
  std::atomic<int64_t> bytes{0}, done{0};  // the samples' file, and how much of it is in the zip
  std::atomic<bool> stop{false};
  // the job's to write, and the session's to read once it is over
  bool saved = false;
  std::string words, log;

  void run();
};

// The folder that dev_folder() makes, there or not; "": the system names none for downloads.
fs::path dev_folder_path(const SystemPorts &system) {
  const std::string downloads = system.downloads_folder();
  return downloads.empty() ? fs::path() : (file_path(downloads) / "fpvDROID").make_preferred();
}

// "Downloads\fpvDROID", of the folder as dev_folder() gives it.
std::string words_of(const std::string &folder) {
  const fs::path p = file_path(folder);
  return utf8((p.parent_path().filename() / p.filename()).make_preferred());
}

// A capture's name as begin() gives it: "rec-20261225-134602", "rec-20261225-134602-2".
bool own_name(const std::string &name) {
  constexpr std::string_view kShape = "rec-########-######";
  const auto digit = [](char c) { return c >= '0' && c <= '9'; };
  if (name.size() < kShape.size()) return false;
  for (size_t i = 0; i < kShape.size(); i++)
    if (kShape[i] == '#' ? !digit(name[i]) : name[i] != kShape[i]) return false;
  const std::string_view nth = std::string_view(name).substr(kShape.size());
  return nth.empty() || (nth.size() > 1 && nth[0] == '-' && std::all_of(nth.begin() + 1, nth.end(), digit));
}

// The captures in the folder that are whole and not in a zip: those of a run that was closed before it had saved them.
// By their names, oldest first. `log` says of those that are not whole.
std::vector<std::string> left_in(const std::string &folder, std::string &log) {
  std::vector<std::string> names;
  std::error_code e;
  for (const auto &f : fs::directory_iterator(file_path(folder), e)) {
    const std::string name = utf8(f.path().stem());
    if (f.path().extension() != ".pk48" || !own_name(name)) continue;
    const auto beside_it = [&](const char *end) { return fs::exists(file_path(beside(folder, name + end)), e); };
    if (beside_it(".zip")) continue;
    if (beside_it(".json")) names.push_back(name);
    else log += (log.empty() ? "" : ", ") + name + ".pk48 has no .json: left as it is";
  }
  std::sort(names.begin(), names.end());
  return names;
}

void Save::run() {
  const auto file = [&](const char *end) { return prefix + end; };
  std::error_code e;
  std::ifstream json(file_path(file(".json")), std::ios::binary);
  const auto meta = Json::parse(std::string(std::istreambuf_iterator<char>(json), {}));
  json.close();
  const std::uintmax_t size = fs::file_size(file_path(file(".pk48")), e);
  if (e || !meta || !meta->is(Json::Kind::Object)) {
    words = tr(Txt::dev_capture_not_written);
    log = "not saved: no " + name + ".pk48 or .json";
    return;
  }
  bytes = static_cast<int64_t>(size);
  const bool with_seq = fs::exists(file_path(file(".seq")), e);
  Zip zip(file(".zip"));
  const bool good = zip.add_file(name + ".pk48", file(".pk48"), &done, &stop) &&
                    zip.add_file(name + ".json", file(".json")) &&
                    (!with_seq || zip.add_file(name + ".seq", file(".seq"))) &&
                    zip.add(name + "-log.txt", logs_text(settings, system)) && zip.finish();
  if (!good) {
    words = tr(Txt::dev_capture_not_saved, {tr(zip.made() ? Txt::dev_cannot_publish : Txt::dev_cannot_create)});
    log = name + ".zip not saved: " + zip.error();
    return;
  }
  for (const char *end : {".pk48", ".seq", ".json"}) fs::remove(file_path(file(end)), e);
  const bool cut = (*meta)["cut_short"].flag();
  words = tr(cut ? Txt::dev_capture_saved_cut : Txt::dev_capture_saved, {name + ".zip", size_words(zip.size())});
  if (const int percent = left_out_percent(*meta)) words += ". " + tr(Txt::dev_capture_left_out, {percent});
  log = name + ".zip saved, " + std::to_string(zip.size() / 1'000'000) + " MB" + (cut ? ", cut short" : "");
  if (const int64_t left = (*meta)["left_out"].whole()) log += ", " + std::to_string(left) + " blocks left out";
  saved = true;
}
}  // namespace

// ---------------------------------------------------------------------------------------- the texts and their folder
std::string file_stamp() { return time_words("%Y%m%d-%H%M%S"); }

std::string dev_folder(const SystemPorts &system) {
  const fs::path folder = dev_folder_path(system);
  if (folder.empty()) return "";
  std::error_code e;
  fs::create_directories(folder, e);
  return fs::is_directory(folder, e) ? utf8(folder) : "";
}

Kept keep_text(const SystemPorts &system, const std::string &name, const std::string &text) {
  const std::string folder = dev_folder(system);
  if (folder.empty()) return {tr(Txt::dev_cannot_create), "no folder for it", ""};
  WholeFile file(beside(folder, name));
  if (file.write(text.data(), text.size()) && file.finish()) return {"", "", folder};
  return {tr(file.made() ? Txt::dev_cannot_publish : Txt::dev_cannot_create), file.error(), folder};
}

std::string logs_text(const Settings &s, const SystemPorts &system) {
  const std::string log = system.log_file(), home = home_folder();
  const std::string log_name = utf8(file_path(log).filename());
  std::string text = "fpvDROID " + app_version() + " " + app_commit() + ", " + system.system_line() + "\n";
  text += "saved " + time_words("%Y-%m-%d %H:%M:%S %z") + "\n";
  text += "settings: " + settings_words(s) + "\n";
  // (a path that some call cannot take is a likely fault on Windows, and does not show in "~")
  if (std::any_of(home.begin(), home.end(), [](char c) { return static_cast<unsigned char>(c) > 127; }))
    text += "~: the user's folder, whose name is not plain ASCII\n";
  text += "\n==== " + log_name + " ====\n" + end_of(log);
  text += "\n==== " + log_name + ".1: the run before ====\n" + end_of(log + ".1");
  hide_home(text, home);
  return text;
}

// ---------------------------------------------------------------------------------------- captures, and the logs
struct DevTools::Impl {
  Engine &engine;
  SettingsStore &settings;
  const SystemPorts system;
  Worker &worker, &asks;
  const std::function<void(const std::string &)> say;
  std::string folder_words;  // "Downloads\fpvDROID": known once the folder has been asked for
  // What comes back from the worker once this has gone is nobody's.
  const std::shared_ptr<int> here = std::make_shared<int>();

  std::string asked;  // the capture under way, by its prefix (a path without endings), until the radio has ended it
  std::string name;   // ... its files' name without their endings: "rec-20261225-134602"
  DevState::Capture capture = DevState::Capture::Idle;  // (Saving: `saving` is there)
  double done_s = 0, total_s = 0, written = 0;
  std::string words;
  bool placing = false;     // Waiting, and not asked of the radio yet: the folder is being looked into
  bool taken_back = false;  // ... and it is not to be
  std::shared_ptr<Save> saving;
  std::vector<std::shared_ptr<Save>> finishing;  // those an earlier run left, being made into their zips
  std::set<std::string> names;  // of this run's captures
  int64_t over_at = 0;          // when the last one was over, saved or not
  // the series it is of (nth 0: it is on its own)
  double seconds = 0;
  int nth = 0;
  bool goes_on = false;

  bool saving_logs = false;
  std::string logs;

  Impl(Engine &e, SettingsStore &s, const SystemPorts &ports, Worker &w, Worker &a,
       std::function<void(const std::string &)> notice)
      : engine(e), settings(s), system(ports), worker(w), asks(a), say(std::move(notice)) {}
  ~Impl() {
    // the app ends: the three files stay as they are, for the next start
    if (saving) saving->stop = true;
    for (const auto &job : finishing) job->stop = true;
  }

  // The rate a capture is reckoned at: the one a watch is asked to run at. (One that has fallen back to 20 takes half
  // as much.)
  int msps() const {
    if (!engine.superspeed()) {  // on USB 2, or no adapter has been opened yet
      const auto st = RadioStatus::parse(engine.status());
      if (st && st->open && !st->usb3) return kUsb2Msps;
    }
    const Settings s = settings.get();
    return s.sample_rate == RateChoice::R20 && !s.hdzero ? 20 : 40;
  }

  DevState state() const {
    DevState st;
    st.capture = capture;
    st.done_s = done_s, st.total_s = total_s;
    st.written = written;
    if (saving && saving->bytes > 0)
      st.written = static_cast<double>(saving->done) / static_cast<double>(saving->bytes);
    st.words = words;
    if (capture == DevState::Capture::Saved && goes_on) st.words += ". " + tr(Txt::dev_capture_next, {kPauseS});
    st.nth = nth, st.goes_on = goes_on;
    st.msps = msps();
    st.saving_logs = saving_logs, st.logs = logs;
    st.folder = folder_words;
    return st;
  }
  // (DevState::capturing(), without the asking about for the rest of it)
  bool capturing() const {
    DevState st;
    st.capture = capture, st.goes_on = goes_on;
    return st.capturing();
  }

  // The folder for it is asked for and looked into, then the radio is asked for it: Waiting from here on.
  void begin() {
    struct Place {
      std::string folder, name;
      std::optional<int64_t> free;
    };
    const auto place = std::make_shared<Place>();
    capture = DevState::Capture::Waiting;
    words.clear();
    placing = true;
    taken_back = false;
    // the three files and the zip made of them, which are there together for a while
    const int64_t need = capture_bytes(seconds, msps()) * 2 + kSpareBytes;
    asks.run("IQ capture folder",
             [place, ports = system, had = names, stamp = "rec-" + file_stamp()] {
               const std::string &folder = place->folder = dev_folder(ports);
               if (folder.empty()) return;
               place->free = ports.free_bytes(folder);
               // Its own name: a recording left from a save that failed may be of this second, or, the clock having
               // been set back, one before it, of which the radio would say that it has ended
               const auto taken = [&](const std::string &n) {
                 std::error_code e;
                 return had.contains(n) || fs::exists(file_path(beside(folder, n + ".pk48")), e) ||
                        fs::exists(file_path(beside(folder, n + ".zip")), e);
               };
               place->name = stamp;
               for (int i = 2; taken(place->name); i++) place->name = stamp + "-" + std::to_string(i);
             },
             [this, there = std::weak_ptr(here), place, need] {
               if (there.expired()) return;
               placing = false;
               if (!place->folder.empty()) folder_words = words_of(place->folder);
               if (taken_back) return over(DevState::Capture::Idle, "");
               if (place->folder.empty()) {
                 engine.log("dev: no folder for an IQ capture");
                 return over(DevState::Capture::Failed, tr(Txt::dev_capture_not_written));
               }
               if (place->free && *place->free < need) {
                 engine.log("dev: no room for an IQ capture of " + std::to_string(std::lround(seconds)) + " s: " +
                            std::to_string(*place->free / 1'000'000) + " MB free");
                 return over(DevState::Capture::Failed,
                             tr(Txt::dev_capture_no_room, {size_words(need), size_words(*place->free)}));
               }
               name = place->name;
               names.insert(name);
               asked = beside(place->folder, name);
               engine.log("dev: IQ capture of " + std::to_string(std::lround(seconds)) + " s -> " + name +
                          (nth > 0 ? ", number " + std::to_string(nth) + " of a series" : ""));
               engine.record_iq(seconds, asked);
             });
  }

  // The capture is over, and how. One that was not saved ends its series.
  void over(DevState::Capture how, std::string what) {
    capture = how;
    words = std::move(what);
    done_s = total_s = written = 0;
    over_at = system.now_ms();
    if (how != DevState::Capture::Saved) goes_on = false;
  }

  void poll() {
    if (asked.empty()) {  // the next of a series, once it is due
      if (!goes_on || saving || placing || system.now_ms() < over_at + kPauseS * 1000) return;
      nth++;
      return begin();
    }
    const auto rec = Json::parse(engine.recording());
    if (!rec) return;
    if ((*rec)["last"].str() == asked) {
      const std::string prefix = std::exchange(asked, "");
      if ((*rec)["last_end"].str() == "failed") over(DevState::Capture::Failed, tr(Txt::dev_capture_not_written));
      else save(prefix);
    } else if ((*rec)["busy"].str() == asked) {
      capture = (*rec)["writing_out"].flag() ? DevState::Capture::WritingOut : DevState::Capture::Capturing;
      done_s = (*rec)["done_s"].num(), total_s = (*rec)["total_s"].num();
      written = (*rec)["written"].num();
    } else if ((*rec)["waiting"].str() != asked) {  // taken back
      asked.clear();
      over(DevState::Capture::Idle, "");
    }
  }

  void save(const std::string &prefix) {
    capture = DevState::Capture::Saving;
    written = 0;
    saving = std::make_shared<Save>();
    saving->name = name, saving->prefix = prefix;
    saving->settings = settings.get();
    saving->system = system;
    worker.run("IQ capture save", [job = saving] { job->run(); },
               [this, there = std::weak_ptr(here), job = saving] {
                 if (there.expired()) return;
                 engine.log("dev: " + job->log);
                 saving.reset();
                 over(job->saved ? DevState::Capture::Saved : DevState::Capture::Failed, job->words);
               });
  }

  // The captures a run before this one was closed in the middle of: found, and each made into its zip as its own would
  // have. One that cannot be is left again, and only the log says so: a full disk is not told of at every start.
  void finish_left() {
    struct Left {
      std::string folder, log;
      std::vector<std::string> names;
    };
    const auto left = std::make_shared<Left>();
    asks.run("IQ captures left",
             [left, ports = system] {
               left->folder = utf8(dev_folder_path(ports));  // (not made for this: most users never need it)
               if (!left->folder.empty()) left->names = left_in(left->folder, left->log);
             },
             [this, there = std::weak_ptr(here), left] {
               if (there.expired()) return;
               if (!left->folder.empty()) folder_words = words_of(left->folder);
               if (!left->log.empty()) engine.log("dev: " + left->log);
               for (const std::string &n : left->names) {
                 if (names.contains(n)) continue;  // (this run's own, which it saves itself)
                 const auto job = std::make_shared<Save>();
                 job->name = n, job->prefix = beside(left->folder, n);
                 job->settings = settings.get();
                 job->system = system;
                 finishing.push_back(job);
                 engine.log("dev: " + n + " was left by an earlier run: saving it");
                 worker.run("IQ capture left",
                            [job] {
                              if (!job->stop) job->run();
                            },
                            [this, there, job] {
                              if (there.expired()) return;
                              std::erase(finishing, job);
                              engine.log("dev: " + job->log);
                              if (job->saved) say(job->words);
                            });
               }
             });
  }

  void save_logs() {
    if (saving_logs) return;
    saving_logs = true;
    const std::string file = "fpvdroid-log-" + file_stamp() + ".txt";
    engine.log("dev: saving the logs as " + file);
    const auto kept = std::make_shared<Kept>();
    worker.run("Save logs",
               [kept, file, s = settings.get(), ports = system] { *kept = keep_text(ports, file, logs_text(s, ports)); },
               [this, there = std::weak_ptr(here), kept, file] {
                 if (there.expired()) return;
                 saving_logs = false;
                 if (!kept->folder.empty()) folder_words = words_of(kept->folder);
                 if (!kept->cause.empty()) engine.log("dev: logs not saved: " + kept->cause);
                 logs = kept->why.empty() ? tr(Txt::dev_logs_saved, {file, folder_words})
                                          : tr(Txt::dev_logs_failed, {kept->why});
               });
  }
};

DevTools::DevTools(Engine &engine, SettingsStore &settings, const SystemPorts &system, Worker &files, Worker &asks,
                   std::function<void(const std::string &)> say)
    : _i(std::make_unique<Impl>(engine, settings, system, files, asks, std::move(say))) {}
DevTools::~DevTools() = default;

void DevTools::start_capture(double seconds, bool again) {
  if (_i->capturing()) return;
  _i->seconds = seconds;
  _i->nth = again ? 1 : 0;
  _i->goes_on = again;
  _i->begin();
}

void DevTools::stop_capture() {
  _i->goes_on = false;
  if (_i->capture != DevState::Capture::Waiting) return;
  if (_i->placing) {  // (the radio has not been asked yet, and will not be)
    _i->taken_back = true;
    return;
  }
  _i->engine.record_iq(0, "");  // (poll() says that it was, or that the radio had begun it already)
  _i->engine.log("dev: IQ capture taken back");
}

void DevTools::finish_left() { _i->finish_left(); }
void DevTools::save_logs() { _i->save_logs(); }
void DevTools::poll() { _i->poll(); }
DevState DevTools::state() const { return _i->state(); }

}  // namespace kp::desk
