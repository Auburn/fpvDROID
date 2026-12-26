// The zip files (app/zip.h), read back by a reader of this test's own, which goes by the format alone and believes
// neither of the two places that say a thing without the other; and the files that are whole or not there (app/files.h).
// By hand: desk_zip_tests make ZIP leaves one, for others to read (unzip -t; python -m zipfile -t).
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
using kp::Recording;
namespace fs = std::filesystem;

namespace {
// ---- a folder of this run's own, with a name that is not ASCII ----
struct Folder {
  fs::path path =
      fs::temp_directory_path() / path_of("fpvdroid zip Größe 測試 " + std::to_string(std::random_device()()));
  Folder() { fs::create_directories(path); }
  ~Folder() { remove_folder(path); }
  std::string operator/(const std::string &name) const {
    const std::u8string s = (path / path_of(name)).u8string();
    return {s.begin(), s.end()};
  }
  size_t files() const {
    return static_cast<size_t>(std::distance(fs::directory_iterator(path), fs::directory_iterator()));
  }
};

void put(const std::string &path, const std::string &bytes) {
  std::ofstream(path_of(path), std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}
std::string get(const std::string &path) {
  std::ifstream in(path_of(path), std::ios::binary);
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
  explicit Reader(const std::string &path) : _f(path_of(path), std::ios::binary | std::ios::ate) {
    if (_f) _size = static_cast<int64_t>(_f.tellg());
  }
  // What is in it, by the list at its end, each looked up at its own place too. Throws where anything is not as it must be.
  std::vector<Read> list() {
    // no comment: the last record is the last 22 bytes
    const std::string end = at(_size - 22, 22);
    must(n(end, 0, 4) == 0x06054b50, "end of central directory");
    must(n(end, 4, 4) == 0 && n(end, 20, 2) == 0, "one disk, no comment");
    const int64_t count = n(end, 10, 2), list_size = n(end, 12, 4), list_at = n(end, 16, 4), list_end = _size - 22;
    must(n(end, 8, 2) == count, "entries on this disk");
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
      const int64_t names = n(h, 28, 2);
      must(n(h, 30, 2) == 0 && n(h, 32, 2) == 0, "no extra field, and no comment of its own");
      r.name = at(from + 46, names);
      r.size = n(h, 24, 4);
      must(n(h, 20, 4) == r.size, "both sizes alike");
      const int64_t own = n(h, 42, 4);
      from += 46 + names;
      // its own header
      must(own == next, "one after another, with no gap");
      const std::string l = at(own, 30);
      must(n(l, 0, 4) == 0x04034b50 && l.substr(4, 2 + 2 + 2 + 4 + 4).size() == 14, "local file header");
      must(l.substr(6, 12) == h.substr(8, 12), "flags, method, time and CRC the same in both");
      must(n(l, 26, 2) == names && at(own + 30, names) == r.name, "the name the same");
      must(n(l, 28, 2) == 0 && n(l, 18, 4) == r.size && n(l, 22, 4) == r.size, "sizes of the local header");
      r.data_at = own + 30 + names;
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

// The first file's bytes as the radio writes them: into the file it is given, which it closes.
void written(Recording::File f, const std::string &bytes) {
  CHECK(f != nullptr);
  if (!f) return;
  std::setvbuf(f.get(), nullptr, _IOFBF, 1 << 20);
  CHECK(std::fwrite(bytes.data(), 1, bytes.size(), f.get()) == bytes.size());
}
uint32_t crc_of(const std::string &bytes) {
  SlowCrc slow;
  slow(bytes.data(), bytes.size());
  return slow.value();
}

void what_goes_in_comes_out() {
  Folder f;
  const std::string big = noise((3 << 20) + 7), text = "{\"samples\":1}\n", zip = f / "out größer.zip";
  const std::time_t before = std::time(nullptr);
  written(Zip::begin(zip, "a.pk48"), big + "of a write that failed");
  {
    Zip z(zip, "a.pk48", static_cast<int64_t>(big.size()), crc_of(big));
    CHECK(z.made());
    CHECK(z.add("a.json", text));
    CHECK(z.add("empty", ""));
    CHECK(z.add("größer.txt", "x"));
    // it has its name only once it is whole
    CHECK(!fs::exists(path_of(zip)) && fs::exists(path_of(zip + ".part")));
    CHECK(z.finish());
    SAME(z.error(), "");
    SAME(z.size(), static_cast<int64_t>(fs::file_size(path_of(zip))));
  }
  CHECK(!fs::exists(path_of(zip + ".part")));
  try {
    Reader r(zip);
    const auto list = r.list();
    const std::string names[] = {"a.pk48", "a.json", "empty", "größer.txt"}, bytes[] = {big, text, "", "x"};
    SAME(list.size(), std::size(names));
    for (size_t i = 0; i < list.size() && i < std::size(names); i++) {
      SAME(list[i].name, names[i]);
      const std::string got = r.at(list[i].data_at, list[i].size);
      CHECK(got == bytes[i]);
      SAME(list[i].crc, crc_of(got));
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

// What is in it cannot be had again: it stays, and can be gone on with once more, whatever was added to it by then.
void one_not_finished_is_gone_on_with_again() {
  Folder f;
  const std::string zip = f / "a.zip", bytes = noise(5000);
  written(Zip::begin(zip, "a"), bytes);
  {
    Zip z(zip, "a", 5000, crc_of(bytes));
    CHECK(z.add("b", "more"));
  }
  SAME(f.files(), size_t(1));
  fs::create_directories(path_of(zip) / "in the way");
  {
    Zip z(zip, "a", 5000, crc_of(bytes));
    CHECK(z.made() && z.add("b", "more") && !z.finish());
    CHECK(z.error().starts_with("cannot be given its name: "));
    CHECK(!z.add("c", "nor anything after it"));
  }
  fs::remove_all(path_of(zip));
  Zip z(zip, "a", 5000, crc_of(bytes));
  CHECK(z.add("b", "more") && z.finish());
  const auto list = Reader(zip).list();
  CHECK(list.size() == 2 && list[0].size == 5000 && list[1].size == 4);
}

void one_that_cannot_be_says_so() {
  Folder f;
  CHECK(!Zip::begin(f / "no such folder/a.zip", "a"));
  Zip none(f / "a.zip", "a", 5, 0);
  CHECK(!none.made());
  SAME(none.error(), "is not there");
  CHECK(!none.add("b", "bytes") && !none.finish());
  written(Zip::begin(f / "a.zip", "a"), "four");
  Zip shorter(f / "a.zip", "a", 5, 0);
  SAME(shorter.error(), "is shorter than it should be");
  Zip larger(f / "a.zip", "a", 0x100000000, 0);
  CHECK(!larger.made() && !larger.add("b", ""));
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
  SAME(read_file(f / "a.txt").value_or("(none)"), "Newer!");
  CHECK(!read_file(f / "not there"));
}

void one_not_finished_leaves_nothing() {
  Folder f;
  {
    WholeFile w(f / "a.txt");
    CHECK(w.made() && w.write("bytes", 5));
    SAME(f.files(), size_t(1));
    CHECK(!w.fail("no more"));
    CHECK(!w.finish());
  }
  SAME(f.files(), size_t(0));
  WholeFile none(f / "no such folder/a.txt");
  CHECK(!none.made() && none.error().starts_with("cannot be created: "));
}
}  // namespace

int main(int argc, char **argv) {
  if (argc == 3 && std::string(argv[1]) == "make") {
    const std::string bytes = noise(1 << 20);
    written(Zip::begin(argv[2], "a.pk48"), bytes);
    Zip z(argv[2], "a.pk48", 1 << 20, crc_of(bytes));
    CHECK(z.add("a.json", "{}") && z.finish());
    return done("zip_tests make");
  }
  what_goes_in_comes_out();
  one_not_finished_is_gone_on_with_again();
  one_that_cannot_be_says_so();
  a_whole_file_takes_the_place_of_an_older_one();
  one_not_finished_leaves_nothing();
  return done("zip_tests");
}
