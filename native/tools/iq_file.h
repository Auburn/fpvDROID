// fpvDROID tools: one antenna's samples of a recording, as int16 I, Q pairs (the 12-bit value << 4), for kp_replay,
// hdz_replay and kp_sim: from a .cs16 file (wsdr_probe's, kp_gen's, the radio's), or from one of the app's IQ captures
// packed as wifi-sdr's pk48 (radio/capture_pack.h): NAME.pk48 holds both antennas, and is read as path A by that name
// and as path B by NAME_b.pk48, the name path B's .cs16 has. Its banks are as long as its file header says (a capture
// of fpvDROID 1.0.1 has none: there NAME.json's bank_samples, 8192 where it says none, and the 8812BU's words) and its
// samples end where NAME.json's samples says (the last bank is filled out with zeros).
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "pk48.h"
#include "recording_meta.h"

namespace kp {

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
    long first = 0;  // where the banks begin
    uint8_t fh[wsdr::pk48::kFileHeader];
    if (std::fread(fh, 1, sizeof fh, _f) == sizeof fh && std::memcmp(fh, "PK48", 4) == 0) {
      const uint32_t n = wsdr::pk48::read_file_header(fh, sizeof fh, &_layout);
      if (!n) return close(), false;  // a version or layout this wifi-sdr does not know
      _bank = n;
      first = static_cast<long>(sizeof fh);
    } else if (const double bs = json_number(txt, "bank_samples"); bs > 0) {
      _bank = static_cast<size_t>(bs);
    }
    // (layout 1, an 8812CU's words, has path B elsewhere: no capture is of one)
    if (_layout != 0 || _bank % wsdr::pk48::kBlock) return close(), false;
    // each bank's header, as pk48.py finds them: a bank cut short at the end (an interrupted write) is not read
    uint8_t h[4];
    for (long at = first; std::fseek(_f, at, SEEK_SET) == 0 && std::fread(h, 1, 4, _f) == 4;) {
      uint32_t v;
      std::memcpy(&v, h, 4);
      const long next = at + 4 + static_cast<long>(v & ~wsdr::pk48::kRaw);
      if (std::fseek(_f, next, SEEK_SET) != 0 || next > size_of(_f)) break;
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
      for (size_t k = 0; k < n; k++) {
        const uint64_t w = _words[i + k] >> (24 * _path);
        iq[2 * (got + k)] = static_cast<int16_t>(static_cast<uint16_t>(w << 4));            // I: bits [11:0] << 4
        iq[2 * (got + k) + 1] = static_cast<int16_t>(static_cast<uint16_t>((w >> 12) << 4));  // Q
      }
      got += n, _at += n;
    }
    return got;
  }

  // To pair `at` from the start. False: past the end, or the file cannot seek.
  bool seek(uint64_t at) {
    if (!_pk48) return _f && std::fseek(_f, static_cast<long>(at * 4), SEEK_SET) == 0;
    if (at > _pairs) return false;
    _at = at;
    return true;
  }
  uint64_t tell() const { return _pk48 ? _at : (_f ? static_cast<uint64_t>(std::ftell(_f)) / 4 : 0); }
  // The pairs in it.
  uint64_t pairs() const { return _pk48 ? _pairs : (_f ? static_cast<uint64_t>(size_of(_f)) / 4 : 0); }

private:
  static long size_of(FILE *f) {
    const long at = std::ftell(f);
    std::fseek(f, 0, SEEK_END);
    const long n = std::ftell(f);
    std::fseek(f, at, SEEK_SET);
    return n;
  }

  bool unpack(size_t b) {
    if (b >= _banks.size()) return false;
    const long at = _banks[b], end = b + 1 < _banks.size() ? _banks[b + 1] : size_of(_f);
    _raw.resize(static_cast<size_t>(end - at));
    if (std::fseek(_f, at, SEEK_SET) != 0 || std::fread(_raw.data(), 1, _raw.size(), _f) != _raw.size()) return false;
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
    _bank = 8192, _layout = 0, _path = 0, _pairs = 0, _at = 0, _in_hand = SIZE_MAX;
  }

  FILE *_f = nullptr;
  // a .pk48
  bool _pk48 = false;
  int _path = 0;                 // 0: A, 1: B (the fields 24 bits up)
  size_t _bank = 8192;           // words a bank
  uint16_t _layout = 0;          // wsdr::pk48's layout of the words (0: the 8812BU's)
  std::vector<long> _banks;      // each bank's header, from the file's start
  uint64_t _pairs = 0, _at = 0;  // the samples in it, and where it is
  size_t _in_hand = SIZE_MAX;    // the bank in _words
  std::vector<uint64_t> _words;
  std::vector<uint8_t> _raw;
};

}  // namespace kp
