// fpvDROID desktop: IQ captures and the logs, saved. See dev_tools.h.
//
// A capture is the radio's own recording (Engine::record_iq, native/radio/recording.h): the watched channel's samples of
// both antennas as they come off the adapter, packed as they come. The radio writes them straight into the zip they are
// for, NAME.zip.part, and what it has to say of them into NAME.json and NAME.seq beside it; poll() follows it there,
// whatever the adapter is doing. Once it has ended the worker puts those two and the logs into the zip, which then gets its
// name, and deletes them. A zip that could not be ended stays as it is, with the two. So does one the app was closed in the
// middle of: the next start ends it (finish_left()).
//
// The folder is the system's to name, and may be on a network that takes its time: it is only asked for, and looked
// into, on a worker.
#include "dev_tools.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <set>
#include <utility>
#include <vector>

#include "files.h"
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
// How long a zip that the radio never ended is left before it is deleted: another fpvDROID may be at it.
constexpr auto kLeftAlone = std::chrono::minutes(10);
constexpr int kUsb2Msps = 5;                 // the one rate a USB 2 link carries (native/radio's kFoldedSel)
// The most of a log that goes with a report, from its end: days of one. Two of them stay under the 25 MB that GitHub
// takes as an attachment.
constexpr std::streamoff kLogBytes = 8 << 20;

// The most a capture can take: the adapter's words, 8 bytes an instant for the two antennas, before they are packed.
int64_t capture_bytes(double seconds, int msps) { return static_cast<int64_t>(seconds * msps * 1e6) * 8; }

std::string beside(const std::string &folder, const std::string &name) {
  return utf8_of(path_of(folder) / path_of(name));
}
// Where the zip of the capture with this prefix (a path without endings) is until it is whole.
std::string part_of(const std::string &prefix) { return WholeFile::part_of(prefix + ".zip"); }

std::string time_words(const char *format) {
  const std::tm t = local_time(std::time(nullptr));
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
  return home && *home ? utf8_of(fs::path(home)) : "";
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
  std::ifstream in(path_of(file), std::ios::binary | std::ios::ate);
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

// A capture whose zip is being ended, shared with the worker's job.
struct Save {
  std::string name, prefix;
  Settings settings;
  SystemPorts system;
  // the job's to write, and the session's to read once it is over
  bool saved = false;
  std::string words, log;

  void run();
};

// The folder that dev_folder() makes, there or not; "": the system names none for downloads.
fs::path dev_folder_path(const SystemPorts &system) {
  const std::string downloads = system.downloads_folder();
  return downloads.empty() ? fs::path() : (path_of(downloads) / "fpvDROID").make_preferred();
}

// "Downloads\fpvDROID", of the folder as dev_folder() gives it.
std::string words_of(const std::string &folder) {
  const fs::path p = path_of(folder);
  return utf8_of((p.parent_path().filename() / p.filename()).make_preferred());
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

// The captures in the folder that the radio has ended and whose zip has not been: those of a run that was closed first. By
// their names, oldest first. One that the radio never ended, as the app was killed under it, is of no use to anybody:
// deleted, and `log` says so.
std::vector<std::string> left_in(const std::string &folder, std::string &log) {
  std::vector<std::string> names, dead;
  std::error_code e;
  const std::string end = part_of("");
  for (const auto &f : fs::directory_iterator(path_of(folder), e)) {
    std::string name = utf8_of(f.path().filename());
    if (!name.ends_with(end) || !own_name(name.erase(name.size() - end.size()))) continue;
    std::error_code none;
    if (fs::exists(path_of(beside(folder, name + ".json")), none)) names.push_back(name);
    else if (const auto at = fs::last_write_time(f.path(), none);
             !none && fs::file_time_type::clock::now() - at > kLeftAlone)
      dead.push_back(name);
  }
  for (const std::string &name : dead) {
    if (fs::remove(path_of(part_of(beside(folder, name))), e))
      log += (log.empty() ? "" : ", ") + name + " was never ended: deleted";
    fs::remove(path_of(beside(folder, name + ".seq")), e);
  }
  std::sort(names.begin(), names.end());
  return names;
}

void Save::run() {
  const auto json = read_file(prefix + ".json"), seq = read_file(prefix + ".seq");
  const auto meta = json ? Json::parse(*json) : std::nullopt;
  const int64_t samples = meta ? (*meta)["pk48_bytes"].whole() : 0;
  if (samples <= 0) {  // (without the radio's account of them nobody can say where they end)
    words = tr(Txt::dev_capture_not_written);
    log = "not saved: no " + name + ".json that says what there is";
    return;
  }
  Zip zip(prefix + ".zip", name + ".pk48", samples, static_cast<uint32_t>((*meta)["pk48_crc32"].whole()));
  const bool good = zip.add(name + ".json", *json) && (!seq || zip.add(name + ".seq", *seq)) &&
                    zip.add(name + "-log.txt", logs_text(settings, system)) && zip.finish();
  if (!good) {
    words = tr(Txt::dev_capture_not_saved, {tr(Txt::dev_cannot_publish)});
    log = name + ".zip not saved: " + zip.error();
    return;
  }
  std::error_code e;
  for (const char *end : {".seq", ".json"}) fs::remove(path_of(prefix + end), e);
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
  return fs::is_directory(folder, e) ? utf8_of(folder) : "";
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
  const std::string log_name = utf8_of(path_of(log).filename());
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
  DevState::Capture capture = DevState::Capture::Idle;
  double done_s = 0, total_s = 0, written = 0;
  std::string words;
  bool placing = false;     // Waiting, and not asked of the radio yet: the folder is being looked into
  bool taken_back = false;  // ... and it is not to be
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
  ~Impl() {  // the app ends: one still waiting for samples goes; one under way is ended by the next start
    if (!asked.empty()) take_back();
  }

  // The rate a capture is reckoned at: the one a watch is asked to run at. (One that has fallen back to 20 takes half
  // as much.)
  int msps() const {
    if (!engine.superspeed()) {  // on USB 2, or no adapter has been opened yet
      const RadioStatus st = engine.status();
      if (st.open && !st.usb3) return kUsb2Msps;
    }
    const Settings s = settings.get();
    return s.sample_rate == RateChoice::R20 && !s.hdzero ? 20 : 40;
  }

  DevState state() const {
    DevState st;
    st.capture = capture;
    st.done_s = done_s, st.total_s = total_s;
    st.written = written;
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

  // The folder for it is asked for and looked into, and its zip begun there; then the radio is asked for it. Waiting from
  // here on.
  void begin() {
    struct Place {
      std::string folder, name;
      std::optional<int64_t> free;
      Recording::File into;  // the zip, where the samples go (null: it could not be begun)
      std::string why;       // ... for this
    };
    const auto place = std::make_shared<Place>();
    capture = DevState::Capture::Waiting;
    words.clear();
    placing = true;
    taken_back = false;
    const int64_t need = capture_bytes(seconds, msps()) + kSpareBytes;
    asks.run("IQ capture folder",
             [place, need, ports = system, had = names, stamp = "rec-" + file_stamp()] {
               const std::string &folder = place->folder = dev_folder(ports);
               if (folder.empty()) return;
               place->free = ports.free_bytes(folder);
               if (place->free && *place->free < need) return;
               // Its own name: a recording left from a save that failed may be of this second, or, the clock having
               // been set back, one before it, of which the radio would say that it has ended
               const auto taken = [&](const std::string &n) {
                 std::error_code e;
                 return had.contains(n) || fs::exists(path_of(beside(folder, n + ".zip")), e) ||
                        fs::exists(path_of(part_of(beside(folder, n))), e);
               };
               place->name = stamp;
               for (int i = 2; taken(place->name); i++) place->name = stamp + "-" + std::to_string(i);
               place->into = Zip::begin(beside(folder, place->name + ".zip"), place->name + ".pk48");
               if (!place->into) place->why = std::strerror(errno);
             },
             [this, there = std::weak_ptr(here), files = &worker, place, need] {
               const std::string prefix = beside(place->folder, place->name);
               if (there.expired() || taken_back) {
                 if (std::exchange(place->into, nullptr)) drop(*files, prefix);
                 if (there.expired()) return;
               }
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
               if (!place->into) {
                 engine.log("dev: " + place->name + ".zip cannot be begun: " + place->why);
                 return over(DevState::Capture::Failed, tr(Txt::dev_capture_not_written));
               }
               name = place->name;
               names.insert(name);
               asked = prefix;
               engine.log("dev: IQ capture of " + std::to_string(std::lround(seconds)) + " s -> " + name +
                          (nth > 0 ? ", number " + std::to_string(nth) + " of a series" : ""));
               engine.record_iq(seconds, asked, std::move(place->into));
             });
  }

  // A zip that was begun, and that no samples will come into.
  static void drop(Worker &files, const std::string &prefix) {
    files.run("IQ capture dropped",
              [prefix] {
                std::error_code e;
                fs::remove(path_of(part_of(prefix)), e);
              },
              [] {});
  }
  // The one asked for, if the radio has not begun it.
  void take_back() {
    if (engine.recording().waiting != asked) return;
    engine.record_iq(0, "", nullptr);
    if (engine.recording().busy == asked) return;  // (it has, just now)
    engine.log("dev: IQ capture taken back");
    drop(worker, std::exchange(asked, ""));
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
      if (!goes_on || capture == DevState::Capture::Saving || placing || system.now_ms() < over_at + kPauseS * 1000) return;
      nth++;
      return begin();
    }
    const Recording::Progress rec = engine.recording();
    if (rec.last == asked) {
      save(std::exchange(asked, ""));
    } else if (rec.busy == asked) {
      capture = rec.writing_out ? DevState::Capture::WritingOut : DevState::Capture::Capturing;
      done_s = rec.done_s, total_s = rec.total_s;
      written = rec.written;
    }
  }

  std::shared_ptr<Save> make_save(const std::string &of, const std::string &prefix) const {
    return std::make_shared<Save>(Save{of, prefix, settings.get(), system, false, {}, {}});
  }

  void save(const std::string &prefix) {
    capture = DevState::Capture::Saving;
    written = 0;
    const auto job = make_save(name, prefix);
    worker.run("IQ capture save", [job] { job->run(); },
               [this, there = std::weak_ptr(here), job] {
                 if (there.expired()) return;
                 engine.log("dev: " + job->log);
                 over(job->saved ? DevState::Capture::Saved : DevState::Capture::Failed, job->words);
               });
  }

  // The captures a run before this one was closed in the middle of: found, and the zip of each ended as its own run would
  // have. One that cannot be is left again, and only the log says so: a full disk is not told of at every start.
  void finish_left() {
    struct Left {
      std::string folder, log;
      std::vector<std::string> names;
    };
    const auto left = std::make_shared<Left>();
    asks.run("IQ captures left",
             [left, ports = system] {
               left->folder = utf8_of(dev_folder_path(ports));  // (not made for this: most users never need it)
               if (!left->folder.empty()) left->names = left_in(left->folder, left->log);
             },
             [this, there = std::weak_ptr(here), left] {
               if (there.expired()) return;
               if (!left->folder.empty()) folder_words = words_of(left->folder);
               if (!left->log.empty()) engine.log("dev: " + left->log);
               for (const std::string &n : left->names) {
                 if (names.contains(n)) continue;  // (this run's own, which it saves itself)
                 const auto job = make_save(n, beside(left->folder, n));
                 engine.log("dev: " + n + " was left by an earlier run: saving it");
                 worker.run("IQ capture left", [job] { job->run(); },
                            [this, there, job] {
                              if (there.expired()) return;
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
  _i->take_back();
  if (_i->asked.empty()) _i->over(DevState::Capture::Idle, "");  // (else it has begun, and runs to its end)
}

void DevTools::finish_left() { _i->finish_left(); }
void DevTools::save_logs() { _i->save_logs(); }
void DevTools::poll() { _i->poll(); }
DevState DevTools::state() const { return _i->state(); }

}  // namespace kp::desk
