// fpvDROID desktop: files. See files.h.
#include "files.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fstream>
#include <iterator>
#include <system_error>
#include <thread>
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

namespace kp::desk {

namespace fs = std::filesystem;

fs::path path_of(const std::string &utf8) { return fs::path(std::u8string(utf8.begin(), utf8.end())); }
std::string utf8_of(const fs::path &p) {
  const std::u8string s = p.u8string();
  return {s.begin(), s.end()};
}

FILE *open_file(const fs::path &p, const char *mode) {
#ifdef _WIN32
  return _wfopen(p.c_str(), std::wstring(mode, mode + std::strlen(mode)).c_str());
#else
  return std::fopen(p.c_str(), mode);
#endif
}

std::optional<std::string> read_file(const std::string &path) {
  std::ifstream in(path_of(path), std::ios::binary);
  if (!in) return std::nullopt;
  std::string all(std::istreambuf_iterator<char>(in), {});
  if (in.bad()) return std::nullopt;
  return all;
}

std::tm local_time(std::time_t t) {
  std::tm tm{};
#ifdef _WIN32
  localtime_s(&tm, &t);
#else
  localtime_r(&t, &tm);
#endif
  return tm;
}

namespace {
bool seek(FILE *f, int64_t at, int from) {
#ifdef _WIN32
  return _fseeki64(f, at, from) == 0;
#else
  return fseeko(f, static_cast<off_t>(at), from) == 0;
#endif
}
bool onto_disk(FILE *f) {
#ifdef _WIN32
  return std::fflush(f) == 0 && _commit(_fileno(f)) == 0;
#else
  return std::fflush(f) == 0 && fsync(fileno(f)) == 0;
#endif
}
std::string because(const char *what) { return std::string(what) + ": " + std::strerror(errno); }
}  // namespace

WholeFile::WholeFile(const std::string &path) : _path(path_of(path)), _part(path_of(part_of(path))), _stays(false) {
  _f = open_file(_part, "wb");
  _made = _f != nullptr;
  if (!_made) fail(because("cannot be created"));
}

WholeFile::WholeFile(const std::string &path, int64_t size)
    : _path(path_of(path)), _part(path_of(part_of(path))), _stays(true) {
  std::error_code e;
  const std::uintmax_t there = fs::file_size(_part, e);
  if (e || there < static_cast<std::uintmax_t>(size)) {
    fail(e ? "is not there" : "is shorter than it should be");
    return;
  }
  if (there > static_cast<std::uintmax_t>(size)) fs::resize_file(_part, static_cast<std::uintmax_t>(size), e);
  if (!e) _f = open_file(_part, "r+b");
  _made = _f && seek(_f, 0, SEEK_END);
  _size = size;
  if (!_made) fail(e ? "cannot be cut to its size" : because("cannot be opened"));
}

WholeFile::~WholeFile() {
  if (_f) give_up();
}

void WholeFile::give_up() {
  if (_f) std::fclose(_f);
  _f = nullptr;
  std::error_code e;
  if (!_stays) fs::remove(_part, e);
}

bool WholeFile::fail(const std::string &why) {
  if (_error.empty()) _error = why;
  return false;
}

bool WholeFile::write(const void *bytes, size_t n) {
  if (!_f || !_error.empty()) return false;
  if (std::fwrite(bytes, 1, n, _f) != n) return fail(because("cannot be written"));
  _size += static_cast<int64_t>(n);
  return true;
}

bool WholeFile::rewrite(int64_t at, const void *bytes, size_t n) {
  if (!_f || !_error.empty()) return false;
  if (seek(_f, at, SEEK_SET) && std::fwrite(bytes, 1, n, _f) == n && seek(_f, 0, SEEK_END)) return true;
  return fail(because("cannot be written"));
}

bool WholeFile::finish() {
  if (!_error.empty() || !_f) return false;
  bool good = onto_disk(_f);  // (what did not fit may show only here)
  if (!good) fail(because("cannot be written"));
  good = std::fclose(_f) == 0 && good;
  _f = nullptr;
  std::error_code e;
  // (Windows refuses for as long as a virus scanner is reading what has just been written, or an indexer the older one)
  for (int tries = 20; good && tries > 0; tries--) {
    fs::rename(_part, _path, e);
    if (!e) return true;
    if (tries > 1) std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  fail(e ? "cannot be given its name: error " + std::to_string(e.value()) : "cannot be closed");
  give_up();
  return false;
}

}  // namespace kp::desk
