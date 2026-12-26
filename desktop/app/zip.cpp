// fpvDROID desktop: the .zip of an IQ capture. See zip.h. The format is PKWARE's APPNOTE.TXT.
#include "zip.h"

#include <algorithm>
#include <ctime>

#include "radio/crc32.h"  // (native)

namespace kp::desk {

namespace {
// The most one may come to: without the zip64 extension its sizes and places are 32 bits. (A capture's samples are 3.2 GB
// at the most, 10 s of them before they are packed.)
constexpr int64_t kMost = 0xffffffff;

// A header's fields, each as many bytes as its type has, the lowest first.
class Fields {
public:
  Fields &u16(size_t v) { return put(v, 2); }
  Fields &u32(size_t v) { return put(v, 4); }
  Fields &text(std::string_view s) { return bytes.append(s), *this; }
  std::string bytes;

private:
  Fields &put(uint64_t v, int n) {
    for (int i = 0; i < n; i++) bytes.push_back(static_cast<char>(v >> 8 * i & 255));
    return *this;
  }
};

constexpr uint32_t kVersion = 20;  // "version needed to extract": 2.0

// "general purpose bit flag": bit 11, the name is UTF-8 (said only where it matters: some readers balk at it)
uint32_t flags_of(const std::string &name) {
  return std::any_of(name.begin(), name.end(), [](char c) { return static_cast<unsigned char>(c) > 127; }) ? 1 << 11 : 0;
}

uint32_t dos_time(std::time_t at) {
  const std::tm t = local_time(at);
  const auto n = [](int v) { return static_cast<uint32_t>(v); };
  return n(t.tm_year - 80) << 25 | n(t.tm_mon + 1) << 21 | n(t.tm_mday) << 16 | n(t.tm_hour) << 11 | n(t.tm_min) << 5 |
         n(t.tm_sec) / 2;
}
}  // namespace

std::string Zip::header(const Entry &e, uint32_t when) {  // "local file header"
  return Fields()
      .u32(0x04034b50).u16(kVersion).u16(flags_of(e.name)).u16(0 /* stored */).u32(when)
      .u32(e.crc).u32(e.size).u32(e.size).u16(e.name.size()).u16(0).text(e.name).bytes;
}

Recording::File Zip::begin(const std::string &path, const std::string &first) {
  const std::filesystem::path part = path_of(WholeFile::part_of(path));
  const std::string room = header({first, 0, 0, 0}, 0);  // (what it says is put right once the bytes are there)
  Recording::File f(open_file(part, "wb"));
  if (!f || std::fwrite(room.data(), 1, room.size(), f.get()) != room.size() || std::fflush(f.get()) != 0) return nullptr;
  f.reset();
  return Recording::File(open_file(part, "ab"));  // (opened anew, as whoever writes them sets its buffer first)
}

Zip::Zip(const std::string &path, const std::string &first, int64_t size, uint32_t crc)
    : _out(path, static_cast<int64_t>(header({first, 0, 0, 0}, 0).size()) + size), _when(dos_time(std::time(nullptr))) {
  if (!room_for(0)) return;
  _entries.push_back({first, static_cast<uint32_t>(size), crc, 0});
  const std::string h = header(_entries.back(), _when);
  _out.rewrite(0, h.data(), h.size());
}

// n bytes more, and the list at the end
bool Zip::room_for(int64_t n) { return _out.size() + n < kMost - (1 << 20) || _out.fail("too much for a .zip"); }

bool Zip::add(const std::string &name, std::string_view bytes) {
  if (!room_for(static_cast<int64_t>(bytes.size()))) return false;
  _entries.push_back({name, static_cast<uint32_t>(bytes.size()), crc32(0, bytes.data(), bytes.size()),
                      static_cast<uint32_t>(_out.size())});
  const std::string h = header(_entries.back(), _when);
  return _out.write(h.data(), h.size()) && _out.write(bytes.data(), bytes.size());
}

bool Zip::finish() {
  const int64_t list_at = _out.size();
  Fields f;
  for (const Entry &e : _entries) {  // "central directory header" of each
    f.u32(0x02014b50).u16(kVersion).u16(kVersion).u16(flags_of(e.name)).u16(0).u32(_when);
    f.u32(e.crc).u32(e.size).u32(e.size).u16(e.name.size()).u16(0);
    f.u16(0).u16(0).u16(0).u32(0).u32(e.at).text(e.name);  // no comment, disk 0, no attributes
  }
  const size_t list_size = f.bytes.size(), n = _entries.size();
  // "end of central directory record"
  f.u32(0x06054b50).u16(0).u16(0).u16(n).u16(n).u32(list_size).u32(static_cast<size_t>(list_at)).u16(0);
  return _out.write(f.bytes.data(), f.bytes.size()) && _out.finish();
}

}  // namespace kp::desk
