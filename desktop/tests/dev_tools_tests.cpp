// The Developer options' IQ captures and logs (app/dev_tools.h), against a radio that records when the test says so and
// a worker that works when it is told to: the Android app's DevOptionsScenariosTest. All in a folder whose name is not
// ASCII, as a user's may be.
#include "app/dev_tools.h"

#include <cstdlib>
#include <deque>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <random>
#include <regex>
#include <thread>

#include "app/files.h"
#include "app/json.h"
#include "app/status_words.h"
#include "app/text.h"
#include "app/versions.h"
#include "app/zip.h"
#include "checks.h"
#include "radio/crc32.h"

using namespace kp::desk;
using kp::Recording;
namespace fs = std::filesystem;

namespace {
using Capture = DevState::Capture;

void put(const fs::path &path, const std::string &bytes) {
  std::ofstream(path, std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}
std::string get(const fs::path &path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), {}};
}
bool has(const std::string &text, const std::string &what) { return text.find(what) != std::string::npos; }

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

// The radio's recordings, as native/radio/recording.h has them: a request waits until the test has it taken up, which
// writes its samples into the file given, and ends it.
struct FakeEngine : Engine {
  struct Asked {
    double seconds;
    std::string prefix;
  };
  std::vector<Asked> asked;
  std::vector<std::string> said;
  bool is_open = true, usb3 = true;
  Recording::Progress now;
  Recording::File into;  // of the one that waits, or is under way

  std::string prefix() const { return asked.back().prefix; }
  std::string name() const { return utf8_of(path_of(prefix()).filename()); }
  size_t captures() const {
    size_t n = 0;
    for (const Asked &a : asked) n += a.seconds > 0;
    return n;
  }
  static std::string samples() {
    std::string s;
    for (int i = 0; i < 1000; i++) s += static_cast<char>(i);
    return s;
  }
  void runs(double so_far, bool with_seq = true) {
    now.busy = std::exchange(now.waiting, "");
    now.total_s = asked.back().seconds, now.done_s = so_far;
    const std::string bytes = samples() + "of a write that failed";
    CHECK(into && std::fwrite(bytes.data(), 1, bytes.size(), into.get()) == bytes.size());
    if (with_seq) put(path_of(now.busy + ".seq"), samples());
  }
  void writes_out(double share, bool cut = false) {
    if (!cut) now.done_s = now.total_s;
    now.writing_out = true, now.written = share;
  }
  void ends(Recording::End how = Recording::End::Whole, int64_t instants = 250, int64_t left_out = 0) {
    into.reset();
    const std::string bytes = samples();
    put(path_of(now.busy + ".json"),
        "{\"format\":\"pk48\",\"sample_rate\":40000000,\"samples\":" + std::to_string(instants) + ",\"pk48\":\"" +
            utf8_of(path_of(now.busy).filename()) + ".pk48\",\"pk48_bytes\":" + std::to_string(bytes.size()) +
            ",\"pk48_crc32\":" + std::to_string(kp::crc32(0, bytes.data(), bytes.size())) +
            ",\"bank_samples\":4096,\"left_out\":" + std::to_string(left_out) +
            (how == Recording::End::Cut ? ",\"cut_short\":true" : "") + "}\n");
    const std::string ended = now.busy;
    now = {};
    now.last = ended, now.last_end = how;
  }

  std::string usb3_switch(const Adapter &) override { return ""; }
  std::string open(const Adapter &) override { return ""; }
  void close() override {}
  bool superspeed() override { return usb3; }
  void scan(double, bool) override {}
  void watch(double, bool, bool) override {}
  void idle() override {}
  void sweep(double, double) override {}
  Spectrum spectrum(double, double) override { return {}; }
  void stream_test(int, double) override {}
  bool set_signal(const Settings &) override { return false; }
  void set_picture(const Settings &) override {}
  void set_view(const Settings &) override {}
  void set_card_label(const std::string &) override {}
  void hold_picture(int) override {}
  int64_t picture_generation() override { return 0; }
  RadioStatus status() override {
    RadioStatus st;
    st.open = is_open, st.usb3 = usb3;
    return st;
  }
  PictureDelay latency() override { return {}; }
  void record_iq(double seconds, const std::string &prefix, Recording::File file) override {
    asked.push_back({seconds, prefix});
    now.waiting = seconds > 0 ? prefix : "";
    if (now.busy.empty()) into = std::move(file);
  }
  Recording::Progress recording() override { return now; }
  void log(const std::string &line) override { said.push_back(line); }
};

struct Bench {
  fs::path home =
      fs::temp_directory_path() / path_of("fpvdroid dev Größe 測試 " + std::to_string(std::random_device()()));
  fs::path folder = home / "Downloads" / "fpvDROID", log = home / "config" / "fpvdroid.log";
  int64_t now = 5'000'000;
  std::optional<int64_t> free = 500'000'000'000;
  std::function<void()> on_free;  // the folder has been made, and is asked for its room
  FakeEngine engine;
  HandWorker worker;
  SettingsStore settings{""};
  std::unique_ptr<DevTools> dev;
  std::vector<std::string> notices;
  int folder_asked = 0;  // how often the system was asked for the downloads folder

  Bench() {
    fs::create_directories(home / "Downloads");
    fs::create_directories(home / "config");
    begin();
  }
  // The app's start, also once more over what an earlier run left in the folders.
  void begin() {
    dev = std::make_unique<DevTools>(engine, settings, ports(), worker, worker,
                                     [this](const std::string &s) { notices.push_back(s); });
    folder_asked = 0;
  }
  // A capture is asked for, and the folder for it has been looked into.
  void start(double seconds, bool again) {
    dev->start_capture(seconds, again);
    worker.work();
  }
  ~Bench() {
    dev.reset();
    remove_folder(home);
  }
  SystemPorts ports() {
    SystemPorts p;
    p.now_ms = [this] { return now; };
    p.downloads_folder = [this] {
      folder_asked++;
      return utf8_of(home / "Downloads");
    };
    p.log_file = [this] { return utf8_of(log); };
    p.system_line = [] { return std::string("Windows 11 26300, a processor, 64 GB"); };
    p.free_bytes = [this](const std::string &path) {
      CHECK(fs::is_directory(path_of(path)));
      if (on_free) on_free();
      return free;
    };
    return p;
  }
  void advance(int64_t ms) {  // a poll every 250 ms, and the worker keeps up
    for (const int64_t end = now + ms; now < end;) {
      now += 250;
      dev->poll();
      worker.work();
    }
  }
  // The capture asked for is taken whole and saved: its name.
  std::string captured() {
    const std::string name = engine.name();
    engine.runs(5);
    engine.ends();
    advance(250);
    SAME(dev->state().capture, Capture::Saved);
    CHECK(has(dev->state().words, "Saved " + name + ".zip"));
    return name;
  }
  std::vector<std::string> files() const {
    std::vector<std::string> names;
    std::error_code e;
    for (const auto &f : fs::directory_iterator(folder, e)) names.push_back(utf8_of(f.path().filename()));
    std::sort(names.begin(), names.end());
    return names;
  }
  std::string size_of(const std::string &name) const {
    return size_words(static_cast<int64_t>(fs::file_size(folder / path_of(name))));
  }
};

// A zip's files, in order, by their own headers (the zip as such: zip_tests).
std::vector<std::pair<std::string, std::string>> unzip(const fs::path &path) {
  const std::string z = get(path);
  std::vector<std::pair<std::string, std::string>> files;
  const auto n = [&](size_t at, int bytes) {
    size_t v = 0;
    while (bytes-- > 0) v = v << 8 | static_cast<uint8_t>(z[at + static_cast<size_t>(bytes)]);
    return v;
  };
  for (size_t at = 0; at + 30 < z.size() && n(at, 4) == 0x04034b50;) {
    const size_t size = n(at + 18, 4), name = n(at + 26, 2), data = at + 30 + name + n(at + 28, 2);
    files.emplace_back(z.substr(at + 30, name), z.substr(data, size));
    at = data + size;
  }
  return files;
}
std::vector<std::string> names_of(const std::vector<std::pair<std::string, std::string>> &files) {
  std::vector<std::string> names;
  for (const auto &f : files) names.push_back(f.first);
  return names;
}
using Names = std::vector<std::string>;

// ---------------------------------------------------------------------------------------- one capture
void a_capture_is_one_zip_of_the_samples_and_what_goes_with_them() {
  Bench b;
  put(b.log, "12:00:00.000 I status: watch 5760.0 MHz\n");
  SAME(b.dev->state().capture, Capture::Idle);
  b.start(2, false);
  SAME(b.dev->state().folder, utf8_of(fs::path("Downloads/fpvDROID").make_preferred()));
  SAME(b.engine.captures(), size_t(1));
  SAME(b.engine.asked.back().seconds, 2.0);
  const std::string name = b.engine.name();
  CHECK(std::regex_match(name, std::regex("rec-\\d{8}-\\d{6}")));
  CHECK(path_of(b.engine.prefix()).parent_path() == b.folder);
  SAME(b.dev->state().capture, Capture::Waiting);
  CHECK(b.dev->state().capturing());
  b.advance(500);
  SAME(b.dev->state().capture, Capture::Waiting);
  b.start(5, true);  // (one at a time)
  SAME(b.engine.captures(), size_t(1));

  b.engine.runs(1.5);
  b.advance(250);
  DevState st = b.dev->state();
  SAME(st.capture, Capture::Capturing);
  NEAR(st.done_s, 1.5, 1e-6);
  NEAR(st.total_s, 2, 1e-6);
  SAME(st.nth, 0);
  b.dev->save_logs();  // the logs meanwhile
  CHECK(b.dev->state().saving_logs);
  b.advance(250);
  CHECK(!b.dev->state().saving_logs);
  // all of it taken, what the disk could not store as fast as it came still being written out
  b.engine.writes_out(0.6);
  b.advance(250);
  SAME(b.dev->state().capture, Capture::WritingOut);
  NEAR(b.dev->state().written, 0.6, 1e-6);

  b.engine.ends();
  b.dev->poll();
  SAME(b.dev->state().capture, Capture::Saving);
  CHECK(b.dev->state().capturing());
  SAME(b.dev->state().written, 0.0);
  b.advance(250);
  st = b.dev->state();
  SAME(st.capture, Capture::Saved);
  CHECK(!st.capturing());
  SAME(st.words, "Saved " + name + ".zip · " + b.size_of(name + ".zip"));
  // one file: the recording's own have gone
  Names left = b.files();
  std::erase_if(left, [](const std::string &n) { return n.starts_with("fpvdroid-log-"); });
  SAME(left, Names{name + ".zip"});
  const auto files = unzip(b.folder / (name + ".zip"));
  SAME(names_of(files), (Names{name + ".pk48", name + ".json", name + ".seq", name + "-log.txt"}));
  if (files.size() == 4) {
    CHECK(files[0].second == FakeEngine::samples() && files[2].second == FakeEngine::samples());
    const auto meta = Json::parse(files[1].second);
    CHECK(meta && (*meta)["pk48"].str() == name + ".pk48");
    CHECK(files[3].second.starts_with("fpvDROID " + app_version() + " " + app_commit()));
    CHECK(has(files[3].second, "==== fpvdroid.log ====\n12:00:00.000 I status: watch"));
  }
  SAME(b.engine.said.back(), "dev: " + name + ".zip saved, 0 MB");
}

void one_cut_short_is_saved_and_one_that_cannot_begin_says_so() {
  Bench b;
  b.start(5, false);
  const std::string name = b.engine.name();
  b.engine.runs(0.5);
  b.engine.writes_out(0.3, true);
  b.advance(250);
  SAME(b.dev->state().capture, Capture::WritingOut);
  b.engine.ends(Recording::End::Cut);
  b.advance(250);
  SAME(b.dev->state().words, "Cut short when the adapter closed. Saved what came: " + name + ".zip · " +
                                 b.size_of(name + ".zip"));
  CHECK(has(b.engine.said.back(), ", cut short"));
  b.on_free = [&] { fs::remove_all(b.folder); };  // (gone again before its zip is made)
  b.start(5, false);
  SAME(b.dev->state().capture, Capture::Failed);
  SAME(b.dev->state().words, tr(Txt::dev_capture_not_written));
  CHECK(!b.dev->state().capturing());
  SAME(b.engine.captures(), size_t(1));
  CHECK(has(b.engine.said.back(), ".zip cannot be begun: "));
}

void one_waiting_can_be_taken_back() {
  Bench b;
  b.start(5, false);
  b.advance(250);
  b.dev->stop_capture();
  SAME(b.engine.asked.back().seconds, 0.0);
  SAME(b.engine.asked.back().prefix, "");
  SAME(b.dev->state().capture, Capture::Idle);
  b.advance(250);
  SAME(b.files(), Names{});  // (the zip begun for it goes)
  b.start(5, false);  // and a new one be asked for at once
  SAME(b.engine.captures(), size_t(2));
  CHECK(b.engine.asked[0].prefix != b.engine.asked[2].prefix);  // (of the same second, perhaps)
}

void one_the_radio_had_begun_when_taken_back_runs_to_its_end() {
  Bench b;
  b.start(5, false);
  const std::string name = b.engine.name();
  b.engine.runs(0.2);  // taken up before the next poll could say so
  b.dev->stop_capture();
  b.advance(250);
  SAME(b.dev->state().capture, Capture::Capturing);
  b.engine.ends();
  b.advance(250);
  SAME(b.dev->state().capture, Capture::Saved);
  SAME(b.files(), Names{name + ".zip"});
}

void a_failed_save_says_why_and_keeps_the_recording() {
  Bench b;
  b.start(5, false);
  const std::string name = b.engine.name();
  fs::create_directories(b.folder / (name + ".zip") / "in the way");
  b.engine.runs(5);
  b.engine.ends();
  b.advance(250);
  SAME(b.dev->state().capture, Capture::Failed);
  SAME(b.dev->state().words, "Not saved: Cannot finish the file");
  CHECK(has(b.engine.said.back(), name + ".zip not saved: cannot be given its name: "));
  SAME(b.files(), (Names{name + ".json", name + ".seq", name + ".zip", name + ".zip.part"}));
  // the next one, under its own name though made in the same second
  b.start(5, false);
  CHECK(b.engine.name() != name);
  const std::string second = b.captured();
  CHECK(fs::exists(b.folder / (second + ".zip")) && fs::exists(b.folder / (name + ".zip.part")));
  // with the way free, the next start ends it
  fs::remove_all(b.folder / (name + ".zip"));
  b.begin();
  b.dev->finish_left();
  b.worker.work();
  SAME(b.files(), (Names{name + ".zip", second + ".zip"}));
  SAME(names_of(unzip(b.folder / (name + ".zip"))),
       (Names{name + ".pk48", name + ".json", name + ".seq", name + "-log.txt"}));
}

void one_without_the_radios_account_of_it_is_left_as_it_is() {
  for (const char *account : {"", "{\"samples\":", "{\"samples\":250}"}) {
    Bench b;
    b.start(5, false);
    const std::string name = b.engine.name();
    b.engine.runs(5);
    b.engine.ends();
    put(b.folder / (name + ".json"), account);
    b.advance(250);
    SAME(b.dev->state().words, tr(Txt::dev_capture_not_written));
    SAME(b.files(), (Names{name + ".json", name + ".seq", name + ".zip.part"}));
  }
}

void one_without_a_seq_is_saved_without() {
  Bench b;
  b.start(5, false);
  const std::string name = b.engine.name();
  b.engine.runs(5, false);
  b.engine.ends();
  b.advance(250);
  SAME(names_of(unzip(b.folder / (name + ".zip"))), (Names{name + ".pk48", name + ".json", name + "-log.txt"}));
}

void what_was_left_out_of_it_is_said() {
  const auto words = [](int64_t samples, int64_t left_out) {
    Bench b;
    b.start(5, false);
    const std::string name = b.engine.name();
    b.engine.runs(5);
    b.engine.ends(Recording::End::Whole, samples, left_out);
    b.advance(250);
    const std::string start = "Saved " + name + ".zip · " + b.size_of(name + ".zip"), all = b.dev->state().words;
    CHECK(all.starts_with(start));
    return all.substr(std::min(all.size(), start.size()));
  };
  SAME(words(4096 * 87 + 100, 12), ". 12% of it left out: the disk stored it too slowly");  // 12 blocks of 100
  SAME(words(40960000, 1), ". 1% of it left out: the disk stored it too slowly");           // one of thousands: not 0
  SAME(words(40960000, 0), "");
  SAME(words(4096, 1).substr(0, 5), ". 50%");  // one of two
  SAME(words(4097, 1).substr(0, 5), ". 33%");  // one of three, the last not full
}

void no_room_is_said_before_anything_is_asked_of_the_radio() {
  Bench b;
  // 5 s at 40 MS/s: 1.6 GB, and 200 MB to spare
  b.free = 1'799'999'999;
  b.start(5, true);
  SAME(b.dev->state().words, "Not enough room on the disk: 1.8 GB needed, 1.8 GB free");
  SAME(b.files(), Names{});
  SAME(b.dev->state().capture, Capture::Failed);
  CHECK(b.engine.asked.empty() && !b.dev->state().capturing());
  b.advance(5000);
  CHECK(b.engine.asked.empty());
  b.free = 1'800'000'000;
  b.start(5, false);
  SAME(b.engine.captures(), size_t(1));
}

void where_the_room_is_not_known_it_is_tried() {
  Bench b;
  b.free = std::nullopt;
  b.start(5, false);
  SAME(b.engine.captures(), size_t(1));
}

void with_no_folder_there_is_no_capture_and_no_log() {
  Bench b;
  put(b.folder, "a file of that name");
  b.start(5, true);
  SAME(b.dev->state().words, tr(Txt::dev_capture_not_written));
  CHECK(b.engine.asked.empty() && !b.dev->state().capturing());
  b.dev->save_logs();
  b.advance(250);
  SAME(b.dev->state().logs, "Not saved: Cannot create the file");
  CHECK(has(b.engine.said.back(), "logs not saved: "));
}

// The system may take its time over the folder (one on a network): it is asked on the worker, never by the caller.
void the_folder_is_only_asked_for_on_a_worker() {
  Bench b;
  SAME(b.folder_asked, 0);
  SAME(b.dev->state().folder, "");  // (the menu has its own word for it until then)
  b.dev->start_capture(5, false);
  SAME(b.folder_asked, 0);
  SAME(b.dev->state().capture, Capture::Waiting);
  CHECK(b.dev->state().capturing() && b.engine.asked.empty());
  b.dev->start_capture(5, false);  // (one at a time)
  b.dev->poll();
  SAME(b.worker.jobs.size(), size_t(1));
  b.worker.work();
  SAME(b.engine.captures(), size_t(1));
  SAME(b.dev->state().folder, utf8_of(fs::path("Downloads/fpvDROID").make_preferred()));
  const std::string name = b.captured();
  // taken back before the folder has answered: the radio is never asked
  b.dev->start_capture(5, true);
  b.dev->stop_capture();
  b.worker.work();
  SAME(b.dev->state().capture, Capture::Idle);
  SAME(b.files(), Names{name + ".zip"});
  b.advance(6000);
  SAME(b.engine.asked.size(), size_t(1));
}

// What it is reckoned at: on USB 2 the link's own rate whatever is set, and HDZero is at 40 whatever is.
void a_capture_is_reckoned_at_the_rate_a_watch_will_have() {
  Bench b;
  SAME(b.dev->state().msps, 40);
  b.settings.update([](Settings &s) { s.sample_rate = RateChoice::R20; });
  SAME(b.dev->state().msps, 20);
  b.settings.update([](Settings &s) { s.hdzero = true; });
  SAME(b.dev->state().msps, 40);
  b.engine.usb3 = false;
  SAME(b.dev->state().msps, 5);
  b.engine.is_open = false;  // no adapter: as set
  SAME(b.dev->state().msps, 40);
  b.settings.update([](Settings &s) { s.hdzero = false; });
  SAME(b.dev->state().msps, 20);
}

// ---------------------------------------------------------------------------------------- a series
void repeated_captures_go_on_until_stopped() {
  Bench b;
  b.start(2, true);
  const std::string first = b.engine.name();
  b.advance(250);
  SAME(b.dev->state().nth, 1);
  CHECK(b.dev->state().goes_on);
  // recorded, but the disk slow to end its zip: nothing more is asked for however long that takes
  b.engine.runs(2);
  b.engine.ends();
  for (int i = 0; i < 24; i++) b.now += 250, b.dev->poll();
  SAME(b.engine.captures(), size_t(1));
  SAME(b.dev->state().capture, Capture::Saving);
  b.worker.work();
  SAME(b.dev->state().words, "Saved " + first + ".zip · " + b.size_of(first + ".zip") + ". The next one starts in 2 s");
  CHECK(b.dev->state().capturing());
  b.advance(1750);
  SAME(b.engine.captures(), size_t(1));
  b.advance(250);  // 2 s after it was saved, as long as the first
  SAME(b.engine.captures(), size_t(2));
  SAME(b.engine.asked.back().seconds, 2.0);
  const std::string second = b.engine.name();
  CHECK(second != first);
  b.engine.runs(0.5);
  b.advance(250);
  SAME(b.dev->state().nth, 2);
  SAME(b.dev->state().capture, Capture::Capturing);
  // stopped: the one under way runs to its end and is saved, and none follows it
  b.dev->stop_capture();
  CHECK(!b.dev->state().goes_on);
  SAME(b.engine.captures(), b.engine.asked.size());  // (it was not taken back)
  b.engine.ends();
  b.advance(250);
  SAME(b.dev->state().words, "Saved " + second + ".zip · " + b.size_of(second + ".zip"));
  SAME(b.dev->state().nth, 2);
  b.advance(6000);
  SAME(b.engine.captures(), size_t(2));
  SAME(b.files().size(), size_t(2));
}

void a_series_can_be_stopped_between_two_and_while_one_waits() {
  Bench b;
  b.start(5, true);
  b.captured();
  CHECK(has(b.dev->state().words, "The next one"));
  b.dev->stop_capture();
  CHECK(!b.dev->state().capturing() && !has(b.dev->state().words, "The next one"));
  b.advance(6000);
  SAME(b.engine.captures(), size_t(1));
  // begun again, from 1; the second waits for samples and is taken back
  b.start(5, true);
  SAME(b.dev->state().nth, 1);
  b.captured();
  b.advance(2500);
  SAME(b.engine.captures(), size_t(3));
  SAME(b.dev->state().nth, 2);
  SAME(b.dev->state().capture, Capture::Waiting);
  b.dev->stop_capture();
  SAME(b.engine.asked.back().seconds, 0.0);
  b.advance(6000);
  SAME(b.engine.captures(), size_t(3));
  SAME(b.dev->state().capture, Capture::Idle);
  // and one on its own again
  b.start(5, false);
  SAME(b.dev->state().nth, 0);
  b.captured();
  b.advance(6000);
  SAME(b.engine.captures(), size_t(4));
}

void a_series_outlives_the_adapter_and_ends_with_one_not_saved() {
  Bench b;
  b.start(5, true);
  b.engine.runs(0.5);
  b.engine.ends(Recording::End::Cut);
  b.advance(250);
  CHECK(b.dev->state().words.starts_with("Cut short"));
  b.advance(2500);
  SAME(b.engine.captures(), size_t(2));  // it waits for the adapter
  SAME(b.dev->state().capture, Capture::Waiting);
  fs::create_directories(b.folder / (b.engine.name() + ".zip") / "in the way");
  b.engine.runs(5);
  b.engine.ends();
  b.advance(250);
  SAME(b.dev->state().words, "Not saved: Cannot finish the file");
  SAME(b.dev->state().nth, 2);
  CHECK(!b.dev->state().capturing());
  b.advance(6000);
  SAME(b.engine.captures(), size_t(2));
}

// ---------------------------------------------------------------------------------------- the app ends meanwhile
void what_comes_back_after_the_end_is_nobodys() {
  Bench b;
  b.start(5, false);
  const std::string name = b.engine.name();
  b.engine.runs(5);
  b.engine.ends();
  b.dev->poll();
  b.dev->save_logs();
  const size_t said = b.engine.said.size();
  b.dev.reset();
  b.worker.work();
  SAME(b.engine.said.size(), said);
  // (what the worker had to do it has done)
  Names left = b.files();
  std::erase_if(left, [](const std::string &n) { return n.starts_with("fpvdroid-log-"); });
  SAME(left, Names{name + ".zip"});
  // one that the radio has not begun goes with the app
  b.begin();
  b.start(5, false);
  SAME(b.files().size(), size_t(3));
  b.dev.reset();
  b.worker.work();
  SAME(b.engine.asked.back().seconds, 0.0);
  SAME(b.files().size(), size_t(2));
}

// The next start finds the zip of a capture that was under way, and ends it as that run would have.
void captures_left_by_a_run_that_was_closed_are_saved_at_the_next_start() {
  Bench b;
  b.start(5, false);
  const std::string name = b.engine.name();
  b.engine.runs(3);
  b.advance(250);
  b.dev.reset();
  b.worker.work();
  b.engine.ends(Recording::End::Cut);  // (the radio closes after the rules have ended)
  SAME(b.files(), (Names{name + ".json", name + ".seq", name + ".zip.part"}));
  // beside it: one the process was killed in, long ago and just now, the user's own files, and a capture that is whole
  const auto put_here = [&](const char *file, const char *bytes, int hours_ago = 0) {
    put(b.folder / file, bytes);
    fs::last_write_time(b.folder / file, fs::file_time_type::clock::now() - std::chrono::hours(hours_ago));
  };
  put_here("rec-20260101-120000.zip.part", "half", 1);
  put_here("rec-20260101-120000.seq", "its", 1);
  put_here("rec-20260103-120000.zip.part", "half");
  put_here("rec-flight.zip.part", "the user's", 1);
  put_here("rec-flight.json", "{}", 1);
  put_here("rec-20260102-120000-2.zip", "a zip", 1);

  b.begin();
  b.dev->finish_left();
  SAME(b.folder_asked, 0);
  b.worker.work();
  SAME(b.notices, Names{"Cut short when the adapter closed. Saved what came: " + name + ".zip · " +
                        b.size_of(name + ".zip")});
  Names want = {name + ".zip", "rec-20260102-120000-2.zip", "rec-20260103-120000.zip.part", "rec-flight.json",
                "rec-flight.zip.part"};
  std::sort(want.begin(), want.end());
  SAME(b.files(), want);
  const auto files = unzip(b.folder / (name + ".zip"));
  SAME(names_of(files), (Names{name + ".pk48", name + ".json", name + ".seq", name + "-log.txt"}));
  CHECK(!files.empty() && files[0].second == FakeEngine::samples());
  CHECK(std::any_of(b.engine.said.begin(), b.engine.said.end(), [](const std::string &l) {
    return has(l, "rec-20260101-120000 was never ended: deleted");
  }));
  SAME(b.dev->state().capture, Capture::Idle);  // (it is not this run's capture)
  SAME(b.dev->state().folder, utf8_of(fs::path("Downloads/fpvDROID").make_preferred()));
}

// Whoever never makes one gets no folder for them: each start only looks.
void looking_for_captures_left_makes_no_folder() {
  Bench b;
  b.dev->finish_left();
  b.worker.work();
  CHECK(!fs::exists(b.folder));
  SAME(b.dev->state().folder, utf8_of(fs::path("Downloads/fpvDROID").make_preferred()));
}

// One that still cannot be saved is left again without a word to the user.
void a_capture_left_that_cannot_be_saved_is_only_logged() {
  Bench b;
  b.start(5, false);
  const std::string name = b.engine.name();
  b.engine.runs(5);
  b.dev.reset();
  b.engine.ends();
  fs::create_directories(b.folder / (name + ".zip") / "in the way");
  const Names there = b.files();
  b.begin();
  b.dev->finish_left();
  b.worker.work();
  CHECK(b.notices.empty());
  CHECK(has(b.engine.said.back(), name + ".zip not saved: "));
  SAME(b.files(), there);
}

// ---------------------------------------------------------------------------------------- the logs
void saving_the_logs_writes_one_text_file() {
  Bench b;
  put(b.log, "12:00:00.000 I status: watch 5760.0 MHz\n");
  put(path_of(utf8_of(b.log) + ".1"), "11:00:00.000 I the last line, cut off");
  b.settings.update([](Settings &s) { s.channel_mhz = 5760, s.band = 'F'; });
  b.dev->save_logs();
  b.dev->save_logs();  // (once is enough)
  SAME(b.worker.jobs.size(), size_t(1));
  b.advance(250);
  const Names files = b.files();
  SAME(files.size(), size_t(1));
  if (files.empty()) return;
  CHECK(std::regex_match(files[0], std::regex("fpvdroid-log-\\d{8}-\\d{6}\\.txt")));
  SAME(b.dev->state().logs, "Saved " + files[0] + " in " + b.dev->state().folder);
  const std::string text = get(b.folder / files[0]);
  CHECK(text.starts_with("fpvDROID " + app_version() + " " + app_commit() +
                         ", Windows 11 26300, a processor, 64 GB\nsaved 20"));
  CHECK(has(text, "\nsettings: channel_mhz=5760, band=F, "));
  CHECK(has(text, "\n\n==== fpvdroid.log ====\n12:00:00.000 I status: watch 5760.0 MHz\n\n"));
  CHECK(text.ends_with("\n==== fpvdroid.log.1: the run before ====\n11:00:00.000 I the last line, cut off\n"));
}

void a_log_that_is_not_there_is_none() {
  Bench b;
  const std::string text = logs_text(Settings(), b.ports());
  CHECK(has(text, "==== fpvdroid.log ====\n(none)\n") && has(text, "the run before ====\n(none)\n"));
}

void a_long_log_is_cut_to_its_end_at_a_line() {
  Bench b;
  std::string log;
  for (int i = 0; log.size() < (12u << 20); i++) log += "line " + std::to_string(i) + " of a long one\n";
  put(b.log, log + "the end\n");
  const std::string text = logs_text(Settings(), b.ports());
  CHECK(text.size() > (8u << 20) - 100 && text.size() < (8u << 20) + 4000);
  const size_t from = text.find("==== fpvdroid.log ====\n(the first 4 MB left out)\nline ");
  CHECK(from != std::string::npos);
  CHECK(has(text, " of a long one\nthe end\n\n==== "));
}

// The user's folder mostly has his name in it, and these texts are sent to others.
void the_users_folder_is_not_named() {
  Bench b;
  const std::string home = utf8_of(b.home);
#ifdef _WIN32
  const std::string old = [] {
    const wchar_t *h = _wgetenv(L"USERPROFILE");
    return h ? utf8_of(fs::path(h)) : std::string();
  }();
  _wputenv_s(L"USERPROFILE", b.home.c_str());
  std::string forward = home, quoted;
  std::replace(forward.begin(), forward.end(), '\\', '/');
  for (const char c : home) quoted += c == '\\' ? std::string("\\\\") : std::string(1, c);
  put(b.log, "to " + home + "\\Downloads and " + forward + "/Videos, {\"busy\":\"" + quoted + "\\\\Downloads\\\\x\"} " +
                 home + "2\\y\n");
  const std::string want = "to ~\\Downloads and ~/Videos, {\"busy\":\"~\\\\Downloads\\\\x\"} " + home + "2\\y\n";
#else
  const std::string old = std::getenv("HOME") ? std::getenv("HOME") : "";
  setenv("HOME", home.c_str(), 1);
  put(b.log, "to " + home + "/Downloads and " + home + "2/y\n");
  const std::string want = "to ~/Downloads and " + home + "2/y\n";
#endif
  Settings s;
  s.dvr_folder = utf8_of(b.home / "Videos");
  const std::string text = logs_text(s, b.ports());
  CHECK(has(text, want));
  CHECK(has(text, "dvr_folder=" + utf8_of(fs::path("~/Videos").make_preferred())));
  CHECK(has(text, "\n~: the user's folder, whose name is not plain ASCII\n"));
#ifdef _WIN32
  _wputenv_s(L"USERPROFILE", path_of(old).c_str());
#else
  setenv("HOME", old.c_str(), 1);
#endif
}
}  // namespace

int main() {
  a_capture_is_one_zip_of_the_samples_and_what_goes_with_them();
  one_cut_short_is_saved_and_one_that_cannot_begin_says_so();
  one_waiting_can_be_taken_back();
  one_the_radio_had_begun_when_taken_back_runs_to_its_end();
  a_failed_save_says_why_and_keeps_the_recording();
  one_without_the_radios_account_of_it_is_left_as_it_is();
  one_without_a_seq_is_saved_without();
  what_was_left_out_of_it_is_said();
  no_room_is_said_before_anything_is_asked_of_the_radio();
  where_the_room_is_not_known_it_is_tried();
  with_no_folder_there_is_no_capture_and_no_log();
  the_folder_is_only_asked_for_on_a_worker();
  a_capture_is_reckoned_at_the_rate_a_watch_will_have();
  repeated_captures_go_on_until_stopped();
  a_series_can_be_stopped_between_two_and_while_one_waits();
  a_series_outlives_the_adapter_and_ends_with_one_not_saved();
  what_comes_back_after_the_end_is_nobodys();
  captures_left_by_a_run_that_was_closed_are_saved_at_the_next_start();
  looking_for_captures_left_makes_no_folder();
  a_capture_left_that_cannot_be_saved_is_only_logged();
  saving_the_logs_writes_one_text_file();
  a_log_that_is_not_there_is_none();
  a_long_log_is_cut_to_its_end_at_a_line();
  the_users_folder_is_not_named();
  return done("dev_tools_tests");
}
