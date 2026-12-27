// fpvDROID desktop: what the app's parts need of the system to keep files: their names, the wall clock's time for them, and
// a file that is there whole or not at all.
#pragma once
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <optional>
#include <string>

namespace kp::desk {

// Paths are UTF-8 in the app (Windows' own are not).
std::filesystem::path path_of(const std::string &utf8);
std::string utf8_of(const std::filesystem::path &p);

FILE *open_file(const std::filesystem::path &p, const char *mode);  // as fopen
std::optional<std::string> read_file(const std::string &path);      // all of it; none: it cannot be read

std::tm local_time(std::time_t t);

// A file that has its name only once all of it is on the disk: until then it is "<path>.part". After a failure, or
// finish(), everything more is refused. One thread's.
class WholeFile {
public:
  static std::string part_of(const std::string &path) { return path + ".part"; }

  // Anew. A .part that never comes to its name goes with this object.
  explicit WholeFile(const std::string &path);
  // The .part that somebody else has begun, gone on with behind its first `size` bytes: what lies behind those is cut off.
  // It stays if it does not come to its name, for another try.
  WholeFile(const std::string &path, int64_t size);
  ~WholeFile();
  WholeFile(const WholeFile &) = delete;
  WholeFile &operator=(const WholeFile &) = delete;

  bool made() const { return _made; }  // false: it could not even be begun
  bool write(const void *bytes, size_t n);
  bool rewrite(int64_t at, const void *bytes, size_t n);  // over what is there; write() goes on at the end
  bool finish();  // in the place of an older one
  bool fail(const std::string &why);  // what goes into it cannot be had: false, always
  int64_t size() const { return _size; }
  const std::string &error() const { return _error; }  // for the log, not for the user ("": none)

private:
  void give_up();

  const std::filesystem::path _path, _part;
  const bool _stays;
  FILE *_f = nullptr;
  bool _made = false;
  int64_t _size = 0;
  std::string _error;
};

}  // namespace kp::desk
