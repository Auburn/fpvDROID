// fpvDROID tools: one antenna's samples of a recording, as int16 I, Q pairs (the 12-bit value << 4), for kp_replay,
// hdz_replay and kp_sim: from a .cs16 file (wsdr_probe's, kp_gen's, the radio's up to 1.1.0), or from one of the app's
// recordings packed as wifi-sdr's pk48 (radio/recording.h, capture_pack.h; its IQ captures): NAME.pk48 holds both
// antennas, and is read as path A by that name and as path B by NAME_b.pk48, the name path B's .cs16 had. Its banks
// are as long as its file header says (a capture of fpvDROID 1.0.1 has none: there NAME.json's bank_samples, 8192
// where it says none, and the 8812BU's words) and its samples end where NAME.json's samples says (the last bank is
// filled out with zeros).
// And a recording's bank numbers (BankNumbers: PREFIX.seq), which say where the stream lost banks.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "capture_pack.h"
#include "recording_meta.h"

namespace kp {

// The radio's bank, in samples (a recording's .json says so: bank_samples, where it says anything).
constexpr size_t kRadioBank = 8192;

// PREFIX.seq (radio/recording.h): the number of every bank of a recording, in order. Where the numbers step over
// others, the stream lost those banks while the recording was made, and their samples are not in it.
struct BankNumbers {
  std::vector<uint32_t> seq;
  // False: no such file.
  bool read(const std::string &path) {
    FILE *f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    for (uint32_t n; std::fread(&n, 4, 1, f) == 1;) seq.push_back(n);
    std::fclose(f);
    return true;
  }
  // Banks the stream lost just before the recording's bank i (0: it follows on, or the file has no number for it or
  // for the one before; a number that went back: very many).
  uint32_t missing_before(size_t i) const { return i > 0 && i < seq.size() ? seq[i] - seq[i - 1] - 1 : 0; }
};

class IqFile {
public:
  IqFile() = default;
  IqFile(const IqFile &) = delete;
  IqFile &operator=(const IqFile &) = delete;
  ~IqFile() { close(); }

  // False: no such file (or a .pk48 whose banks cannot be read).
  bool open(const std::string &path) {
    close();
    if (!path.ends_with(".pk48")) {
      _f = std::fopen(path.c_str(), "rb");
      return _f != nullptr;
    }
    std::string file = path;
    _path = 0;
    if (FILE *f = std::fopen(file.c_str(), "rb")) {
      std::fclose(f);
    } else if (path.ends_with("_b.pk48")) {  // path B of NAME.pk48
      file = path.substr(0, path.size() - 7) + ".pk48";
      _path = 1;
    }
    _f = std::fopen(file.c_str(), "rb");
    if (!_f) return false;
    _pk48 = true;
    const std::string base = file.substr(0, file.size() - 5);
    std::ifstream m(base + ".json");
    const std::string txt((std::istreambuf_iterator<char>(m)), {});
    int64_t first = 0;  // where the banks begin
    uint8_t fh[wsdr::pk48::kFileHeader];
    if (std::fread(fh, 1, sizeof fh, _f) == sizeof fh && std::memcmp(fh, "PK48", 4) == 0) {
      const uint32_t n = wsdr::pk48::read_file_header(fh, sizeof fh, &_layout);
      if (!n) return close(), false;  // a version or layout this wifi-sdr does not know
      _bank = n;
      first = static_cast<int64_t>(sizeof fh);
    } else if (const double bs = json_number(txt, "bank_samples"); bs > 0) {
      _bank = static_cast<size_t>(bs);
    }
    // (layout 1, an 8812CU's words, has path B elsewhere: no capture is of one)
    if (_layout != 0 || _bank % wsdr::pk48::kBlock) return close(), false;
    // each bank's header, as pk48.py finds them: a bank cut short at the end (an interrupted write) is not read
    const int64_t size = size_of(_f);
    uint8_t h[4];
    for (int64_t at = first; to(_f, at, SEEK_SET) && std::fread(h, 1, 4, _f) == 4;) {
      uint32_t v;
      std::memcpy(&v, h, 4);
      const int64_t next = at + 4 + static_cast<int64_t>(v & ~wsdr::pk48::kRaw);
      if (next > size) break;
      _banks.push_back(at);
      at = next;
    }
    _pairs = _banks.size() * _bank;
    if (const double s = json_number(txt, "samples"); s >= 0 && s < double(_pairs)) _pairs = static_cast<uint64_t>(s);
    _words.resize(_bank);
    return true;
  }

  // Up to `pairs` I, Q pairs into iq from where the file is; the pairs read (0 at the end).
  size_t read(int16_t *iq, size_t pairs) {
    if (!_pk48) return _f ? std::fread(iq, 4, pairs, _f) : 0;
    size_t got = 0;
    while (got < pairs && _at < _pairs) {
      const size_t b = static_cast<size_t>(_at / _bank);
      if (b != _in_hand && !unpack(b)) break;
      const size_t i = static_cast<size_t>(_at % _bank), n = std::min({pairs - got, _bank - i, size_t(_pairs - _at)});
      for (size_t k = 0; k < n; k++) la_iq(_words[i + k], _path, iq + 2 * (got + k));
      got += n, _at += n;
    }
    return got;
  }

  // To pair `at` from the start. False: past the end, or the file cannot seek.
  bool seek(uint64_t at) {
    if (!_pk48) return _f && to(_f, static_cast<int64_t>(at * 4), SEEK_SET);
    if (at > _pairs) return false;
    _at = at;
    return true;
  }
  uint64_t tell() const { return _pk48 ? _at : (_f ? static_cast<uint64_t>(where(_f)) / 4 : 0); }
  // The pairs in it.
  uint64_t pairs() const { return _pk48 ? _pairs : (_f ? static_cast<uint64_t>(size_of(_f)) / 4 : 0); }

private:
  // (Windows' long is 32 bits, and a capture of 10 s can be more than 2 GB)
  static bool to(FILE *f, int64_t at, int from) {
#ifdef _WIN32
    return _fseeki64(f, at, from) == 0;
#else
    return fseeko(f, static_cast<off_t>(at), from) == 0;
#endif
  }
  static int64_t where(FILE *f) {
#ifdef _WIN32
    return _ftelli64(f);
#else
    return static_cast<int64_t>(ftello(f));
#endif
  }
  static int64_t size_of(FILE *f) {
    const int64_t at = where(f);
    to(f, 0, SEEK_END);
    const int64_t n = where(f);
    to(f, at, SEEK_SET);
    return n;
  }

  bool unpack(size_t b) {
    if (b >= _banks.size()) return false;
    const int64_t at = _banks[b], end = b + 1 < _banks.size() ? _banks[b + 1] : size_of(_f);
    _raw.resize(static_cast<size_t>(end - at));
    if (!to(_f, at, SEEK_SET) || std::fread(_raw.data(), 1, _raw.size(), _f) != _raw.size()) return false;
    if (!wsdr::pk48::decode(_raw.data(), _raw.size(), _bank, reinterpret_cast<uint8_t *>(_words.data()), _layout))
      return false;
    _in_hand = b;
    return true;
  }

  void close() {
    if (_f) std::fclose(_f);
    _f = nullptr;
    _pk48 = false;
    _banks.clear();
    _bank = kRadioBank, _layout = 0, _path = 0, _pairs = 0, _at = 0, _in_hand = SIZE_MAX;
  }

  FILE *_f = nullptr;
  // a .pk48
  bool _pk48 = false;
  int _path = 0;                 // 0: A, 1: B (the fields 24 bits up)
  size_t _bank = kRadioBank;     // words a bank (NAME.json's bank_samples; the radio's where it says none)
  uint16_t _layout = 0;          // wsdr::pk48's layout of the words (0: the 8812BU's)
  std::vector<int64_t> _banks;   // each bank's header, from the file's start
  uint64_t _pairs = 0, _at = 0;  // the samples in it, and where it is
  size_t _in_hand = SIZE_MAX;    // the bank in _words
  std::vector<uint64_t> _words;
  std::vector<uint8_t> _raw;
};

}  // namespace kp
