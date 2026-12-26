// fpvDROID desktop: a zip file. See zip.h; the format is PKWARE's APPNOTE.TXT, whose names the comments give.
#include "zip.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <ctime>
#include <memory>
#include <thread>
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

namespace kp::desk {

namespace {
constexpr uint32_t kAll32 = 0xffffffff;     // in a 32-bit field: the figure is in the 64-bit one
constexpr size_t kPiece = size_t(1) << 20;  // read and written at a time

struct Close {
  void operator()(FILE *f) const { std::fclose(f); }
};
using File = std::unique_ptr<FILE, Close>;

FILE *open_file(const std::filesystem::path &p, bool to_write) {
#ifdef _WIN32
  FILE *f = _wfopen(p.c_str(), to_write ? L"wb" : L"rb");
#else
  FILE *f = std::fopen(p.c_str(), to_write ? "wb" : "rb");
#endif
  if (f) std::setvbuf(f, nullptr, _IONBF, 0);  // (a MB at a time already)
  return f;
}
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

// ---------------------------------------------------------------------------------------- CRC-32
// Eight bytes at a time ("slicing by 8"): table k has what a byte does with k more after it.
using Tables = std::array<std::array<uint32_t, 256>, 8>;
constexpr Tables crc_tables() {
  Tables t{};
  for (uint32_t i = 0; i < 256; i++) {
    uint32_t c = i;
    for (int bit = 0; bit < 8; bit++) c = c & 1 ? c >> 1 ^ 0xedb88320 : c >> 1;
    t[0][i] = c;
  }
  for (size_t k = 1; k < 8; k++)
    for (size_t i = 0; i < 256; i++) t[k][i] = t[k - 1][i] >> 8 ^ t[0][t[k - 1][i] & 255];
  return t;
}
constexpr Tables kCrc = crc_tables();

// A header's fields, each as many bytes as its type has, the lowest first.
class Fields {
public:
  Fields &u16(uint32_t v) { return put(v, 2); }
  Fields &u32(uint32_t v) { return put(v, 4); }
  Fields &u64(int64_t v) { return put(static_cast<uint64_t>(v), 8); }
  Fields &capped(int64_t v) { return u32(v >= kAll32 ? kAll32 : static_cast<uint32_t>(v)); }
  Fields &text(std::string_view s) { return bytes.append(s), *this; }
  std::string bytes;

private:
  Fields &put(uint64_t v, int n) {
    for (int i = 0; i < n; i++) bytes.push_back(static_cast<char>(v >> 8 * i & 255));
    return *this;
  }
};

constexpr uint32_t kOld = 20, kZip64 = 45;  // "version needed to extract": 2.0, and 4.5 for the 64-bit fields
constexpr int64_t kCrcAt = 14;              // in a local file header

// "general purpose bit flag": bit 11, the name is UTF-8 (said only where it matters: some readers balk at it)
uint32_t flags_of(const std::string &name) {
  return std::any_of(name.begin(), name.end(), [](char c) { return static_cast<unsigned char>(c) > 127; }) ? 1 << 11 : 0;
}

uint32_t dos_time(std::time_t at) {
  std::tm t{};
#ifdef _WIN32
  localtime_s(&t, &at);
#else
  localtime_r(&at, &t);
#endif
  const auto n = [](int v) { return static_cast<uint32_t>(v); };
  return n(t.tm_year - 80) << 25 | n(t.tm_mon + 1) << 21 | n(t.tm_mday) << 16 | n(t.tm_hour) << 11 | n(t.tm_min) << 5 |
         n(t.tm_sec) / 2;
}
}  // namespace

uint32_t crc32(uint32_t crc, const void *bytes, size_t n) {
  const auto *p = static_cast<const uint8_t *>(bytes);
  uint32_t c = ~crc;
  for (; n >= 8; p += 8, n -= 8) {
    uint32_t lo, hi;  // (little-endian, as is every machine this is built for)
    std::memcpy(&lo, p, 4), std::memcpy(&hi, p + 4, 4);
    lo ^= c;
    c = kCrc[7][lo & 255] ^ kCrc[6][lo >> 8 & 255] ^ kCrc[5][lo >> 16 & 255] ^ kCrc[4][lo >> 24] ^
        kCrc[3][hi & 255] ^ kCrc[2][hi >> 8 & 255] ^ kCrc[1][hi >> 16 & 255] ^ kCrc[0][hi >> 24];
  }
  for (; n > 0; p++, n--) c = c >> 8 ^ kCrc[0][(c ^ *p) & 255];
  return ~c;
}

// ---------------------------------------------------------------------------------------- a file, whole or not at all
WholeFile::WholeFile(const std::string &path) : _path(file_path(path)), _part(file_path(path + ".part")) {
  _f = open_file(_part, true);
  _made = _f != nullptr;
  if (!_made) fail(std::string("cannot be created: ") + std::strerror(errno));
}

WholeFile::~WholeFile() {
  if (!_f) return;
  std::fclose(_f);
  std::error_code e;
  std::filesystem::remove(_part, e);
}

bool WholeFile::fail(const std::string &why) {
  if (_error.empty()) _error = why;
  return false;
}

bool WholeFile::write(const void *bytes, size_t n) {
  if (!_f || !_error.empty()) return false;
  if (std::fwrite(bytes, 1, n, _f) != n) return fail(std::string("cannot be written: ") + std::strerror(errno));
  _size += static_cast<int64_t>(n);
  return true;
}

bool WholeFile::rewrite(int64_t at, const void *bytes, size_t n) {
  if (!_f || !_error.empty()) return false;
  if (seek(_f, at, SEEK_SET) && std::fwrite(bytes, 1, n, _f) == n && seek(_f, 0, SEEK_END)) return true;
  return fail(std::string("cannot be written: ") + std::strerror(errno));
}

bool WholeFile::finish() {
  if (!_error.empty() || !_f) return false;
  bool good = onto_disk(_f);  // (what did not fit may show only here)
  if (!good) fail(std::string("cannot be written: ") + std::strerror(errno));
  good = std::fclose(_f) == 0 && good;
  _f = nullptr;
  std::error_code e;
  // (Windows refuses for as long as a virus scanner is reading what has just been written)
  for (int tries = 20; good && tries > 0; tries--) {
    std::filesystem::rename(_part, _path, e);
    if (!e) return true;
    if (tries > 1) std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  if (e) fail("cannot be given its name: error " + std::to_string(e.value()));
  else fail("cannot be closed");
  std::filesystem::remove(_part, e);
  return false;
}

// ---------------------------------------------------------------------------------------- the zip
bool Zip::begin(const std::string &name, int64_t size) {
  if (!_when) _when = dos_time(std::time(nullptr));
  const bool big = size >= kAll32;
  Fields h;  // "local file header"
  h.u32(0x04034b50).u16(big ? kZip64 : kOld).u16(flags_of(name)).u16(0 /* stored */).u32(_when).u32(0 /* crc */);
  h.capped(size).capped(size).u16(static_cast<uint32_t>(name.size())).u16(big ? 20 : 0).text(name);
  if (big) h.u16(1).u16(16).u64(size).u64(size);  // "Zip64 extended information extra field"
  _entries.push_back({name, size, _out.size()});
  return _out.write(h.bytes.data(), h.bytes.size());
}

bool Zip::end(uint32_t crc) {
  _entries.back().crc = crc;
  const std::string bytes = Fields().u32(crc).bytes;
  return _out.rewrite(_entries.back().at + kCrcAt, bytes.data(), bytes.size());
}

bool Zip::add(const std::string &name, std::string_view bytes) {
  return begin(name, static_cast<int64_t>(bytes.size())) && _out.write(bytes.data(), bytes.size()) &&
         end(crc32(0, bytes.data(), bytes.size()));
}

bool Zip::add_file(const std::string &name, const std::string &path, std::atomic<int64_t> *done,
                   const std::atomic<bool> *stop) {
  std::error_code e;
  const std::uintmax_t size = std::filesystem::file_size(file_path(path), e);
  const File in(e ? nullptr : open_file(file_path(path), false));
  if (!in) return _out.fail(name + " cannot be read");
  if (!begin(name, static_cast<int64_t>(size))) return false;
  const std::unique_ptr<uint8_t[]> piece(new uint8_t[kPiece]);
  std::uintmax_t so_far = 0;
  uint32_t crc = 0;
  while (const size_t n = std::fread(piece.get(), 1, kPiece, in.get())) {
    if (stop && *stop) return _out.fail("given up");
    crc = crc32(crc, piece.get(), n);
    so_far += n;
    if (so_far > size || !_out.write(piece.get(), n)) break;
    if (done) *done = static_cast<int64_t>(so_far);
  }
  if (so_far != size) return _out.fail(name + " cannot be read to its end");  // (its size is in the header already)
  return end(crc);
}

bool Zip::finish() {
  const int64_t list_at = _out.size();
  Fields h;
  for (const Entry &e : _entries) {  // "central directory header" of each
    const bool big = e.size >= kAll32, far = e.at >= kAll32;
    Fields wide;
    if (big) wide.u64(e.size).u64(e.size);
    if (far) wide.u64(e.at);
    const uint32_t version = big || far ? kZip64 : kOld;
    h.u32(0x02014b50).u16(version).u16(version).u16(flags_of(e.name)).u16(0).u32(_when).u32(e.crc);
    h.capped(e.size).capped(e.size).u16(static_cast<uint32_t>(e.name.size()));
    h.u16(static_cast<uint32_t>(wide.bytes.empty() ? 0 : 4 + wide.bytes.size()));
    h.u16(0).u16(0).u16(0).u32(0).capped(e.at).text(e.name);  // no comment, disk 0, no attributes
    if (!wide.bytes.empty()) h.u16(1).u16(static_cast<uint32_t>(wide.bytes.size())).text(wide.bytes);
  }
  const int64_t list_size = static_cast<int64_t>(h.bytes.size()), n = static_cast<int64_t>(_entries.size());
  if (list_at >= kAll32) {
    const int64_t end64_at = list_at + list_size;
    // "zip64 end of central directory record", and the "locator" that says where it is
    h.u32(0x06064b50).u64(44).u16(kZip64).u16(kZip64).u32(0).u32(0).u64(n).u64(n).u64(list_size).u64(list_at);
    h.u32(0x07064b50).u32(0).u64(end64_at).u32(1);
  }
  // "end of central directory record"
  h.u32(0x06054b50).u16(0).u16(0).u16(static_cast<uint32_t>(n)).u16(static_cast<uint32_t>(n));
  h.capped(list_size).capped(list_at).u16(0);
  return _out.write(h.bytes.data(), h.bytes.size()) && _out.finish();
}

}  // namespace kp::desk
