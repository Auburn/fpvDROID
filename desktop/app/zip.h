// fpvDROID desktop: a zip file written front to back, for the IQ captures (dev_tools.h). What goes in is stored as it is:
// a capture is gigabytes of samples, which the radio has packed already, beside a few MB of log, so deflate would make
// it no smaller that anybody could notice. What passes 4 GB, a file in it or the whole, is in the format's 64-bit fields.
#pragma once
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace kp::desk {

// A path as the app has it, in UTF-8, for the file system (Windows' own is not).
inline std::filesystem::path file_path(const std::string &utf8) { return std::u8string(utf8.begin(), utf8.end()); }

// The CRC-32 of zip (PNG's, and gzip's) of n more bytes after those that gave `crc` (0: none before).
uint32_t crc32(uint32_t crc, const void *bytes, size_t n);

// A file that has its name only once all of it is on the disk: until then it is "<path>.part", and that goes with this
// object if it never comes to it. After a failure, or finish(), everything more is refused. One thread's.
class WholeFile {
public:
  explicit WholeFile(const std::string &path);  // (in the place of an older one)
  ~WholeFile();
  WholeFile(const WholeFile &) = delete;
  WholeFile &operator=(const WholeFile &) = delete;
  bool made() const { return _made; }  // false: it could not even be begun
  bool write(const void *bytes, size_t n);
  bool rewrite(int64_t at, const void *bytes, size_t n);  // over what is there; write() goes on at the end
  bool finish();
  bool fail(const std::string &why);  // what goes into it cannot be had: false, always
  int64_t size() const { return _size; }
  const std::string &error() const { return _error; }  // for the log, not for the user ("": none)

private:
  std::filesystem::path _path, _part;
  FILE *_f = nullptr;
  bool _made = false;
  int64_t _size = 0;
  std::string _error;
};

class Zip {
public:
  explicit Zip(const std::string &path) : _out(path) {}
  bool made() const { return _out.made(); }
  bool add(const std::string &name, std::string_view bytes);
  // The file at `path`. done: how many of its bytes are in so far, for another thread to look at; stop: set by another
  // thread, it gives up.
  bool add_file(const std::string &name, const std::string &path, std::atomic<int64_t> *done = nullptr,
                const std::atomic<bool> *stop = nullptr);
  bool finish();  // that was all of it
  int64_t size() const { return _out.size(); }
  const std::string &error() const { return _out.error(); }

private:
  struct Entry {
    std::string name;
    int64_t size = 0, at = 0;  // its bytes; where in the zip its header is
    uint32_t crc = 0;
  };
  bool begin(const std::string &name, int64_t size);  // its header: the CRC in it is end()'s to put right
  bool end(uint32_t crc);

  WholeFile _out;
  std::vector<Entry> _entries;
  uint32_t _when = 0;  // for all of them: when the first was added, as DOS wrote a date and a time
};

}  // namespace kp::desk
