// The zip files (app/zip.h), read back by a reader of this test's own, which goes by the format alone and believes
// neither of the two places that say a thing without the other.
// By hand: desk_zip_tests big FILE ZIP puts a file of more than 4 GB into a zip, between two small ones, and reads that
// back; then have others read it (unzip -t; python -m zipfile -t).
#include "app/zip.h"

#include <chrono>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <random>
#include <thread>

#include "checks.h"

using namespace kp::desk;
namespace fs = std::filesystem;

namespace {
// ---- a folder of this run's own, with a name that is not ASCII ----
struct Folder {
  fs::path path =
      fs::temp_directory_path() / file_path("fpvdroid zip Größe 測試 " + std::to_string(std::random_device()()));
  Folder() { fs::create_directories(path); }
  ~Folder() { remove_folder(path); }
  std::string operator/(const std::string &name) const {
    const std::u8string s = (path / file_path(name)).u8string();
    return {s.begin(), s.end()};
  }
  size_t files() const {
    return static_cast<size_t>(std::distance(fs::directory_iterator(path), fs::directory_iterator()));
  }
};

void put(const std::string &path, const std::string &bytes) {
  std::ofstream(file_path(path), std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}
std::string get(const std::string &path) {
  std::ifstream in(file_path(path), std::ios::binary);
  return {std::istreambuf_iterator<char>(in), {}};
}
std::string noise(size_t n) {
  std::mt19937 r(static_cast<uint32_t>(n));
  std::string s(n, '\0');
  for (char &c : s) c = static_cast<char>(r());
  return s;
}

// ---- the CRC as its definition has it, a bit at a time ----
struct SlowCrc {
  uint32_t c = 0xffffffff;
  void operator()(const char *p, size_t n) {
    for (size_t i = 0; i < n; i++) {
      c ^= static_cast<uint8_t>(p[i]);
      for (int bit = 0; bit < 8; bit++) c = c >> 1 ^ (c & 1 ? 0xedb88320 : 0);
    }
  }
  uint32_t value() const { return ~c; }
};

// ---- the reader ----
struct Read {
  std::string name;
  int64_t size = 0;
  uint32_t crc = 0;
  uint32_t flags = 0, version = 0;
  std::tm when{};
  int64_t data_at = 0;
};
class Reader {
public:
  explicit Reader(const std::string &path) : _f(file_path(path), std::ios::binary | std::ios::ate) {
    if (_f) _size = static_cast<int64_t>(_f.tellg());
  }
  // What is in it, by the list at its end, each looked up at its own place too. Throws where anything is not as it must be.
  std::vector<Read> list() {
    // no comment: the last record is the last 22 bytes
    const std::string end = at(_size - 22, 22);
    must(n(end, 0, 4) == 0x06054b50, "end of central directory");
    must(n(end, 4, 4) == 0 && n(end, 20, 2) == 0, "one disk, no comment");
    int64_t count = n(end, 10, 2), list_size = n(end, 12, 4), list_at = n(end, 16, 4), list_end = _size - 22;
    must(n(end, 8, 2) == count, "entries on this disk");
    if (list_at == 0xffffffff) {
      const std::string locator = at(_size - 42, 20);
      must(n(locator, 0, 4) == 0x07064b50 && n(locator, 4, 4) == 0 && n(locator, 16, 4) == 1, "zip64 locator");
      list_end = n(locator, 8, 8);
      const std::string end64 = at(list_end, 56);
      must(n(end64, 0, 4) == 0x06064b50 && n(end64, 4, 8) == 44 && list_end + 56 == _size - 42, "zip64 end");
      must(n(end64, 24, 8) == count && n(end64, 32, 8) == count && n(end64, 40, 8) == list_size, "zip64 end's figures");
      list_at = n(end64, 48, 8);
    }
    must(list_at + list_size == list_end, "the list ends where the end begins");
    std::vector<Read> found;
    int64_t from = list_at, next = 0;
    for (int64_t i = 0; i < count; i++) {
      const std::string h = at(from, 46);
      must(n(h, 0, 4) == 0x02014b50, "central directory header");
      Read r;
      r.version = static_cast<uint32_t>(n(h, 6, 2)), r.flags = static_cast<uint32_t>(n(h, 8, 2));
      must(n(h, 10, 2) == 0, "stored");
      r.crc = static_cast<uint32_t>(n(h, 16, 4));
      const int64_t names = n(h, 28, 2), extras = n(h, 30, 2);
      must(n(h, 32, 2) == 0, "no comment of its own");
      r.name = at(from + 46, names);
      const std::string extra = at(from + 46 + names, extras);
      size_t used = 4;
      const auto wide = [&](int64_t v) {
        if (v != 0xffffffff) return v;
        must(n(extra, 0, 2) == 1 && static_cast<int64_t>(extra.size()) == 4 + n(extra, 2, 2), "zip64 extra");
        used += 8;
        return n(extra, used - 8, 8);
      };
      r.size = wide(n(h, 24, 4));
      must(wide(n(h, 20, 4)) == r.size, "both sizes alike");
      const int64_t own = wide(n(h, 42, 4));
      must(extra.empty() || used == extra.size(), "nothing else in the extra field");
      must((used > 4) == (r.version == 45), "version");
      from += 46 + names + extras;
      // its own header
      must(own == next, "one after another, with no gap");
      const std::string l = at(own, 30);
      must(n(l, 0, 4) == 0x04034b50 && l.substr(4, 2 + 2 + 2 + 4 + 4).size() == 14, "local file header");
      must(l.substr(6, 12) == h.substr(8, 12), "flags, method, time and CRC the same in both");
      const int64_t extra_here = n(l, 28, 2);
      must(n(l, 26, 2) == names && at(own + 30, names) == r.name, "the name the same");
      if (n(l, 18, 4) == 0xffffffff) {
        const std::string x = at(own + 30 + names, extra_here);
        must(extra_here == 20 && n(x, 0, 2) == 1 && n(x, 2, 2) == 16 && n(x, 4, 8) == r.size && n(x, 12, 8) == r.size,
             "zip64 extra of the local header");
      } else {
        must(extra_here == 0 && n(l, 18, 4) == r.size && n(l, 22, 4) == r.size, "sizes of the local header");
      }
      r.data_at = own + 30 + names + extra_here;
      next = r.data_at + r.size;
      const int64_t dos = n(h, 12, 4);
      r.when.tm_year = static_cast<int>(dos >> 25) + 80, r.when.tm_mon = static_cast<int>(dos >> 21 & 15) - 1;
      r.when.tm_mday = static_cast<int>(dos >> 16 & 31), r.when.tm_hour = static_cast<int>(dos >> 11 & 31);
      r.when.tm_min = static_cast<int>(dos >> 5 & 63), r.when.tm_sec = static_cast<int>(dos & 31) * 2;
      found.push_back(r);
    }
    must(from == list_end && next == list_at, "nothing between the parts");
    return found;
  }
  std::string at(int64_t where, int64_t bytes) {
    must(where >= 0 && bytes >= 0 && where + bytes <= _size, "inside the file");
    std::string s(static_cast<size_t>(bytes), '\0');
    _f.seekg(where);
    must(static_cast<bool>(_f.read(s.data(), bytes)) || bytes == 0, "readable");
    return s;
  }

private:
  static int64_t n(const std::string &s, size_t from, size_t bytes) {
    must(from + bytes <= s.size(), "long enough");
    uint64_t v = 0;
    for (size_t i = bytes; i-- > 0;) v = v << 8 | static_cast<uint8_t>(s[from + i]);
    return static_cast<int64_t>(v);
  }
  static void must(bool ok, const char *what) {
    if (!ok) throw std::runtime_error(what);
  }
  std::ifstream _f;
  int64_t _size = 0;
};

void the_crc_is_zips() {
  SAME(crc32(0, "123456789", 9), 0xcbf43926u);  // (the check value every description of it gives)
  SAME(crc32(0, nullptr, 0), 0u);
  const std::string bytes = noise(300);
  for (size_t from = 0; from < 9; from++)
    for (size_t n = 0; n + from <= bytes.size(); n += n < 40 ? 1 : 37) {
      SlowCrc slow;
      slow(bytes.data() + from, n);
      SAME(crc32(0, bytes.data() + from, n), slow.value());
      const size_t half = n / 3;
      SAME(crc32(crc32(0, bytes.data() + from, half), bytes.data() + from + half, n - half), slow.value());
    }
}

void what_goes_in_comes_out() {
  Folder f;
  const std::string big = noise((3 << 20) + 7), text = "{\"samples\":1}\n";
  put(f / "a.pk48", big);
  put(f / "empty", "");
  std::atomic<int64_t> done{0};
  const std::time_t before = std::time(nullptr);
  {
    Zip z(f / "out größer.zip");
    CHECK(z.made());
    CHECK(z.add_file("a.pk48", f / "a.pk48", &done));
    SAME(done.load(), static_cast<int64_t>(big.size()));
    CHECK(z.add("a.json", text));
    CHECK(z.add_file("empty", f / "empty"));
    CHECK(z.add("größer.txt", "x"));
    // it has its name only once it is whole
    CHECK(!fs::exists(file_path(f / "out größer.zip")) && fs::exists(file_path(f / "out größer.zip.part")));
    CHECK(z.finish());
    SAME(z.error(), "");
    SAME(z.size(), static_cast<int64_t>(fs::file_size(file_path(f / "out größer.zip"))));
  }
  CHECK(!fs::exists(file_path(f / "out größer.zip.part")));
  try {
    Reader r(f / "out größer.zip");
    const auto list = r.list();
    const std::string names[] = {"a.pk48", "a.json", "empty", "größer.txt"}, bytes[] = {big, text, "", "x"};
    SAME(list.size(), std::size(names));
    for (size_t i = 0; i < list.size() && i < std::size(names); i++) {
      SAME(list[i].name, names[i]);
      const std::string got = r.at(list[i].data_at, list[i].size);
      CHECK(got == bytes[i]);
      SlowCrc slow;
      slow(got.data(), got.size());
      SAME(list[i].crc, slow.value());
      SAME(list[i].flags, i == 3 ? 1u << 11 : 0u);  // the name that is UTF-8 says so
      SAME(list[i].version, 20u);
      std::tm when = list[i].when;
      when.tm_isdst = -1;
      const std::time_t at = std::mktime(&when);
      CHECK(at >= before - 2 && at <= std::time(nullptr) + 1);
    }
  } catch (const std::exception &e) {
    SAME(std::string("not so: ") + e.what(), "");
  }
}

void an_empty_one_is_one_too() {
  Folder f;
  Zip z(f / "none.zip");
  CHECK(z.finish());
  SAME(get(f / "none.zip").size(), size_t(22));
  CHECK(Reader(f / "none.zip").list().empty());
}

void one_not_finished_leaves_nothing() {
  Folder f;
  {
    Zip z(f / "a.zip");
    CHECK(z.add("a", "bytes"));
    SAME(f.files(), size_t(1));
  }
  SAME(f.files(), size_t(0));
}

void what_cannot_be_read_fails_it() {
  Folder f;
  {
    Zip z(f / "a.zip");
    CHECK(z.add("a", "bytes"));
    CHECK(!z.add_file("b", f / "not there"));
    SAME(z.error(), "b cannot be read");
    CHECK(z.made());
    CHECK(!z.add("c", "more"));  // and nothing after it
    CHECK(!z.finish());
    CHECK(!fs::exists(file_path(f / "a.zip")));
  }
  SAME(f.files(), size_t(0));
#ifdef __linux__  // a file that is not as long as it says
  Zip z(f / "b.zip");
  CHECK(!z.add_file("status", "/proc/self/status"));
  SAME(z.error(), "status cannot be read to its end");
#endif
}

void one_that_cannot_be_made_says_so() {
  Folder f;
  Zip z(f / "no such folder/a.zip");
  CHECK(!z.made());
  CHECK(z.error().starts_with("cannot be created: "));
  CHECK(!z.add("a", "bytes") && !z.finish());
}

void it_can_be_told_to_give_up() {
  Folder f;
  put(f / "a", noise(2 << 20));
  std::atomic<bool> stop{true};
  std::atomic<int64_t> done{0};
  {
    Zip z(f / "a.zip");
    CHECK(!z.add_file("a", f / "a", &done, &stop));
    SAME(done.load(), int64_t(0));
    CHECK(!z.finish());
  }
  SAME(f.files(), size_t(1));
}

void a_whole_file_takes_the_place_of_an_older_one() {
  Folder f;
  put(f / "a.txt", "older, and longer");
  {
    WholeFile w(f / "a.txt");
    CHECK(w.write("newer", 5));
    SAME(get(f / "a.txt"), "older, and longer");  // there until the new one is
    CHECK(w.rewrite(0, "N", 1) && w.write("!", 1));
    CHECK(w.finish());
    CHECK(!w.write("more", 4) && !w.rewrite(0, "m", 1) && !w.finish());
  }
  SAME(get(f / "a.txt"), "Newer!");
  SAME(f.files(), size_t(1));
}

int big(const std::string &source, const std::string &zip) {
  const auto t0 = std::chrono::steady_clock::now();
  const auto since = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
  Zip z(zip);
  CHECK(z.add("first.txt", "first"));
  CHECK(z.add_file("big.pk48", source));
  CHECK(z.add("last.txt", "last"));
  CHECK(z.finish());
  std::printf("%lld bytes written in %.1f s %s\n", static_cast<long long>(z.size()), since(), z.error().c_str());
  try {
    Reader r(zip);
    const auto list = r.list();
    SAME(list.size(), size_t(3));
    SAME(list[1].size, static_cast<int64_t>(fs::file_size(file_path(source))));
    CHECK(list[1].size > 0xffffffff && list[1].version == 45 && list[2].version == 45 && list[0].version == 20);
    SAME(r.at(list[2].data_at, list[2].size), "last");
    std::ifstream in(file_path(source), std::ios::binary);
    std::string piece(1 << 20, '\0');
    uint32_t crc = 0;
    int64_t at = 0;
    bool alike = true;
    while (in.read(piece.data(), static_cast<std::streamsize>(piece.size())) || in.gcount() > 0) {
      const std::string got = r.at(list[1].data_at + at, in.gcount());
      alike = alike && std::memcmp(got.data(), piece.data(), got.size()) == 0;
      crc = crc32(crc, got.data(), got.size());
      at += in.gcount();
    }
    CHECK(alike && at == list[1].size);
    SAME(list[1].crc, crc);
  } catch (const std::exception &e) {
    SAME(std::string("not so: ") + e.what(), "");
  }
  // how fast the CRC is
  const std::string bytes = noise(16 << 20);
  const double from = since();
  uint32_t c = 0;
  for (int i = 0; i < 32; i++) c = crc32(c, bytes.data(), bytes.size());
  std::printf("CRC: %.1f GB/s (%08x)\n", 32.0 * static_cast<double>(bytes.size()) / 1e9 / (since() - from), c);
  return done("zip_tests big");
}
}  // namespace

int main(int argc, char **argv) {
  if (argc == 4 && std::string(argv[1]) == "big") return big(argv[2], argv[3]);
  the_crc_is_zips();
  what_goes_in_comes_out();
  an_empty_one_is_one_too();
  one_not_finished_leaves_nothing();
  what_cannot_be_read_fails_it();
  one_that_cannot_be_made_says_so();
  it_can_be_told_to_give_up();
  a_whole_file_takes_the_place_of_an_older_one();
  return done("zip_tests");
}
