#include "clip_file.h"

#include <sys/stat.h>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <mutex>
#include <set>
#include <string_view>
#include <thread>
#include <vector>

namespace kp::desk {
namespace fs = std::filesystem;
namespace {

constexpr std::string_view kBegins = "fpvDROID", kEnds = ".mp4", kPart = ".part";
// How long a .part with no pictures in it is left before it is deleted: another fpvDROID may be about to write some.
constexpr std::time_t kLeftAlone = 10 * 60;  // s

bool ours(std::string_view name, std::string_view end) {
  return name.starts_with(kBegins) && name.ends_with(end) && name.size() > kBegins.size() + end.size();
}

struct About {
  int64_t bytes = 0, modified = 0;
};
// (std::filesystem's file times are of a clock that not every library can turn into the system's)
bool about(const fs::path &p, About &a) {
#ifdef _WIN32
  struct _stat64 s;
  if (_wstat64(p.c_str(), &s) != 0) return false;
#else
  struct stat s;
  if (::stat(p.c_str(), &s) != 0) return false;
#endif
  a.bytes = static_cast<int64_t>(s.st_size);
  a.modified = static_cast<int64_t>(s.st_mtime);
  return true;
}

// fn(path, its name) for each file in the folder
template <class Fn>
void files_in(const std::string &folder, Fn &&fn) {
  std::error_code e;
  fs::directory_iterator it(path_of(folder), fs::directory_options::skip_permission_denied, e);
  for (; !e && it != fs::directory_iterator(); it.increment(e)) {
    std::error_code kind;
    if (it->is_regular_file(kind)) fn(it->path(), utf8_of(it->path().filename()));
  }
}

// The clips this process is making, which clear_leftovers() must not take for a crash's; and the folders it has
// looked into.
struct UnderWay {
  std::mutex m;
  std::set<fs::path> parts, looked;
};
UnderWay &under_way() {
  static UnderWay u;
  return u;
}

// fn() until it is true, for a few seconds. (On a clip's worker or the files': nobody's picture waits.)
template <class Fn>
bool patiently(Fn &&fn) {
  for (const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);;) {
    if (fn()) return true;
    if (std::chrono::steady_clock::now() >= until) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
}

}  // namespace

fs::path path_of(const std::string &utf8) { return fs::path(std::u8string(utf8.begin(), utf8.end())); }
std::string utf8_of(const fs::path &p) {
  const std::u8string s = p.u8string();
  return std::string(s.begin(), s.end());
}

bool own_clip_name(std::string_view name) {
  constexpr std::string_view kShape = "fpvDROID ####-##-## ##.##.##", kEnd = ".mp4";
  const auto digit = [](char c) { return c >= '0' && c <= '9'; };
  if (name.size() < kShape.size() + kEnd.size() || !name.ends_with(kEnd)) return false;
  for (size_t i = 0; i < kShape.size(); i++)
    if (kShape[i] == '#' ? !digit(name[i]) : name[i] != kShape[i]) return false;
  name.remove_prefix(kShape.size());
  name.remove_suffix(kEnd.size());
  if (name.empty()) return true;
  if (name.size() < 4 || !name.starts_with(" (") || name.back() != ')') return false;
  for (const char c : name.substr(2, name.size() - 3))
    if (!digit(c)) return false;
  return true;
}

PartFile::PartFile(const std::string &folder, std::time_t began) {
  if (folder.empty()) return;
  std::error_code e;
  const fs::path in = path_of(folder);
  fs::create_directories(in, e);  // (a failure shows when the file cannot be made)
  std::tm t{};
#ifdef _WIN32
  localtime_s(&t, &began);
#else
  localtime_r(&began, &t);
#endif
  char when[40];
  std::strftime(when, sizeof when, " %Y-%m-%d %H.%M.%S", &t);
  for (int nth = 1; nth < 100; nth++) {
    const std::string stem = std::string(kBegins) + when + (nth > 1 ? " (" + std::to_string(nth) + ")" : "");
    const fs::path whole = in / path_of(stem + std::string(kEnds));
    const fs::path part = in / path_of(stem + std::string(kEnds) + std::string(kPart));
    if (fs::exists(whole, e) || fs::exists(part, e)) continue;
    if (!std::ofstream(part, std::ios::binary)) return;
    _whole = whole, _part = part;
    std::lock_guard l(under_way().m);
    under_way().parts.insert(part);
    return;
  }
}

PartFile::~PartFile() {
  std::error_code e;
  if (!_part.empty() && !_left) fs::remove(_part, e);
  let_go();
}

void PartFile::let_go() {
  std::lock_guard l(under_way().m);
  under_way().parts.erase(_part);
}

double PartFile::made_whole() {
  double seconds = -1;
  patiently([&] { return (seconds = mp4_made_whole(_part)) >= 0; });
  return seconds;
}

bool PartFile::publish() {
  if (_part.empty() || _left) return false;
  // Windows renames no file that another program has open in its own way: a scanner's look at the new file is over in
  // a moment. (A file already there: rename would put this one in its place.)
  const bool named = patiently([&] {
    std::error_code e;
    if (fs::exists(_whole, e)) return false;
    fs::rename(_part, _whole, e);
    return !e;
  });
  if (!named) {
    leave();
    return false;
  }
  let_go();
  _part.clear();
  return true;
}

void PartFile::leave() {
  _left = true;
  let_go();
}

void clear_leftovers(const std::string &folder) {
  const int64_t now = std::time(nullptr);
  struct Left {
    fs::path p;
    bool old;
  };
  std::vector<Left> left;
  files_in(folder, [&](const fs::path &p, const std::string &name) {
    About a;
    if (!name.ends_with(kPart) || !own_clip_name(std::string_view(name).substr(0, name.size() - kPart.size())) ||
        !about(p, a))
      return;
    std::lock_guard l(under_way().m);
    const auto &mine = under_way().parts;
    const bool being_made = std::any_of(mine.begin(), mine.end(), [&](const fs::path &q) {
      std::error_code e;
      return q == p || fs::equivalent(q, p, e);
    });
    if (!being_made) left.push_back({p, now - a.modified > kLeftAlone});
  });
  for (const Left &l : left) {
    std::error_code e;
    const fs::path whole = fs::path(l.p).replace_extension();  // (takes ".part" off)
    const double seconds = mp4_made_whole(l.p);                // (below 0: another time)
    if (seconds > 0 && !fs::exists(whole, e)) fs::rename(l.p, whole, e);
    else if (seconds == 0 && l.old) fs::remove(l.p, e);
  }
}

std::vector<ClipFile> clips_in(const std::string &folder) {
  bool first;
  {
    std::lock_guard l(under_way().m);
    first = under_way().looked.insert(path_of(folder)).second;
  }
  if (first) clear_leftovers(folder);
  std::vector<ClipFile> clips;
  files_in(folder, [&](const fs::path &p, const std::string &name) {
    About a;
    if (!ours(name, kEnds) || !about(p, a)) return;
    clips.push_back({utf8_of(p), a.bytes, mp4_seconds(p), a.modified});
  });
  // (the names hold the time they began: they order clips of the same second)
  std::sort(clips.begin(), clips.end(), [](const ClipFile &a, const ClipFile &b) {
    return a.modified != b.modified ? a.modified < b.modified : a.path < b.path;
  });
  return clips;
}

}  // namespace kp::desk
