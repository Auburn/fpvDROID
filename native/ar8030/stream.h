// SPDX-License-Identifier: GPL-2.0-or-later
//
// The video an fpvOS air unit sends, cut into whole pictures for a decoder. The stream is H.265 NAL units after start
// codes, with the air unit's own header before each slice: it starts with a byte no NAL unit can start with (the top
// bit set), carries a picture counter at 12..13, and is 55 bytes long. The headers are not H.265 and are left out.
// A header and what follows it are one record, and a record checks itself: 42 bytes of header (byte 1: the sum of
// bytes 2..41; 4..7: the payload's length; 31: the extension's), the extension (06 02 and the payload's XOR in words of
// 32 bits), the payload, and ee 29 55 9f. (Format as described by mh1412/Artosyn-Reverse-Engineering; checked here
// against 15,142 records off the goggles' radio, all of them right.)
// Nothing is handed on before a keyframe that brings its parameter sets: a decoder can start nowhere else.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <utility>
#include <vector>

namespace ar8030 {

// A picture in strips (kestrel-air, asked for with its "strips" command): each strip is its own H.265 stream of the
// picture's rows, top to bottom, with a record of its own, and coded `overlap` rows past each join. Each is handed on by
// itself, led by a unit of an unused type (62, which a decoder passes over) that says which it is.
struct Strip {
  int index, last, overlap, picture;  // picture: 14 bits, the same for the strips of one
};
inline constexpr int kStripsMost = 4;
inline bool strip_of(const uint8_t *d, size_t n, Strip &s) {
  if (n < 11 || d[0] || d[1] || d[2] || d[3] != 1 || d[4] != 0x7C || d[5] != 0x01) return false;
  s = {d[6] & 127, d[7] & 1, d[8] & 127, (d[9] & 127) | (d[10] & 127) << 7};
  return s.index < kStripsMost;
}

class VideoStream {
public:
  // One picture's NAL units, each after 00 00 00 01. key: it can be decoded by itself.
  using Sink = std::function<void(const uint8_t *data, size_t len, bool key)>;
  // damaged: something of the stream is missing or wrong (a slice not as long as its header says, a picture left
  // out), so what follows will not decode properly until a keyframe. After the picture it concerns has been handed on.
  explicit VideoStream(Sink sink, std::function<void()> damaged = {}) : _sink(std::move(sink)), _damaged(std::move(damaged)) {}

  // After damage, hand on nothing until a keyframe, so the last good picture stays up in place of a smeared one: but for
  // kHold pictures at the most (a second), as asking for a keyframe is not quick and damage can come again meanwhile.
  // Records checked, and how many of them were not whole and right, since the stream was made.
  uint64_t records = 0, bad_records = 0;
  bool hold = false;
  int kHold = 4;  // (a member, so that a test can set it: FPVOS_HOLD, wifi_video.h)

  void push(const uint8_t *data, size_t len) {
    _in.insert(_in.end(), data, data + len);
    if (!_started) {  // (the stream may begin part-way through a unit)
      const size_t at = find(0);
      if (at == npos) {
        if (_in.size() > 2) _in.erase(_in.begin(), _in.end() - 2);
        return;
      }
      _in.erase(_in.begin(), _in.begin() + at);
      _started = true;
      _from = 3;
    }
    // _in starts with a start code: a unit ends where the next one starts
    while (_in.size() > 3) {
      // a header's own bytes may look like a start code: not searched
      const size_t skip = _in[3] == kHeader ? 3 + kHeaderSearch : 3;
      const size_t at = find(_from > skip ? _from : skip);
      if (at == npos) {
        _from = _in.size() > 2 ? _in.size() - 2 : 0;
        break;
      }
      record(at);
      unit(_in.data() + 3, at - 3);
      _in.erase(_in.begin(), _in.begin() + at);
      _from = 3;
    }
    if (_in.size() > kLimit) reset();
  }

  void reset() {
    _in.clear();
    _au.clear();
    _rec.clear();
    _started = _has_slice = _key = _sets = _open = false;
    _from = 0;
    _counter = -1;
    _strip = -1;
    for (std::vector<uint8_t> &had : _had) had.clear();
    _want = 0;
    _hurt = false;
    _held = 0;
  }

private:
  static constexpr size_t npos = ~size_t(0);
  static constexpr size_t kHeaderSearch = 50;
  static constexpr uint8_t kHeader = 0x80;
  static constexpr size_t kLimit = 4u << 20;  // no unit is this long: noise

  size_t find(size_t from) const {
    for (size_t i = from; i + 3 <= _in.size(); i++)
      if (_in[i] == 0 && _in[i + 1] == 0 && _in[i + 2] == 1) return i;
    return npos;
  }

  static bool is_header(const uint8_t *u, size_t len) {
    if (len < 42 || u[0] != kHeader) return false;
    unsigned sum = 0;
    for (int i = 2; i < 42; i++) sum += u[i];
    return uint8_t(sum) == u[1];
  }

  // The next _in[0, at) of the stream, before its unit is taken: a record ends where the next header begins, and is
  // judged there, while the picture it belongs to is still the one being made.
  void record(size_t at) {
    if (is_header(_in.data() + 3, at - 3)) {
      check();
      _rec.assign(_in.begin() + 3, _in.begin() + at);
    } else if (!_rec.empty()) {
      _rec.insert(_rec.end(), _in.begin(), _in.begin() + at);
      if (_rec.size() > kLimit) _rec.clear();
    }
  }

  void check() {
    if (_rec.empty()) return;
    const uint8_t *h = _rec.data();
    const size_t ext = h[31], len = h[4] | h[5] << 8 | h[6] << 16 | size_t(h[7]) << 24, from = 42 + ext;
    bool good = len < kLimit && _rec.size() >= from + len + 4 && !std::memcmp(h + from + len, "\xee\x29\x55\x9f", 4);
    // (the extension is fields, each its length, its kind and its value: the XOR is kind 2, and not always the first)
    for (size_t at = 42; good && at + 6 <= from && h[at] >= 2; at += h[at]) {
      if (h[at] != 6 || h[at + 1] != 2) continue;
      uint32_t x = 0;
      for (size_t i = 0; i < len; i++)  // (words of 32 bits; the bytes left over, each into the low byte)
        x ^= uint32_t(h[from + i]) << (i < (len & ~size_t(3)) ? 8 * (i & 3) : 0);
      good = x == (h[at + 2] | h[at + 3] << 8 | h[at + 4] << 16 | uint32_t(h[at + 5]) << 24);
    }
    records++;
    if (!good) bad_records++, hurt();
  }

  void unit(const uint8_t *u, size_t len) {
    while (len && u[len - 1] == 0) len--;  // (the next start code's own leading zero)
    if (len < 3) return;
    // (other things start with the top bit set too, a tag about once a second among them: left out)
    if (u[0] & 0x80) {  // the air unit's header: a new picture's counter ends the one before
      if (u[0] == kHeader && len >= 14) {
        const int counter = u[12] | u[13] << 8;
        // (a block sent again brings its picture's header again: an older picture's does not end the one being made)
        if (_counter >= 0 && ((counter - _counter) & 0xffff) > 0x10000 - 64) return;
        if (counter != _counter) {
          flush();
          if (_counter >= 0 && ((counter - _counter) & 0xffff) != 1) hurt(), report();
        }
        _counter = counter;
        // byte 32: which slice, its top bit a strip; 8: the overlap; 33: kestrel-air's tag
        _strip = len >= 42 && u[33] == 'K' && (u[32] & 0x80) && (u[32] & 0x60) ? u[32] & 0x1f : -1;
        if (_strip >= 0) _strip_last = (u[32] >> 6) & 1, _strip_overlap = u[8] & 127;
        // (bytes 4..7: the length of what follows, less one)
        _want = size_t(u[4] | u[5] << 8 | u[6] << 16 | uint32_t(u[7]) << 24) + 1;
      }
      return;
    }
    const size_t want = _want;
    _want = 0;
    const int type = (u[0] >> 1) & 63;
    const bool slice = type < 32;
    const bool first = slice && (u[2] & 0x80);  // first_slice_segment_in_pic_flag
    // A slice that has just been had, sent again: its header (which counts the pictures) and the first of its data are
    // the same, whatever has happened to the rest.
    if (slice && type < 16 && len >= 8) {  // (not a keyframe's, which may well be the same twice)
      std::vector<uint8_t> head(u, u + (len < 24 ? len : 24));
      head.push_back(uint8_t(_strip));  // (two strips may well begin the same)
      for (const std::vector<uint8_t> &had : _had)
        if (had == head) return;
      _had[_next++ % _had.size()] = head;
    }
    if (first || (type >= 32 && type <= 35) || type == 39) flush();
    // (before a keyframe's slice, the length covers the parameter sets as well, with their four-byte start codes. A
    // slice may be a few bytes longer than said: the air unit puts something of its own behind it now and then)
    if (want && ((type >= 32 && type <= 35) || type == 39)) _want = want > len + 4 ? want - len - 4 : 0;
    else if (want && !slice) _want = want;
    else if (want && (len + 2 < want || len > want + 32)) hurt();
    static constexpr uint8_t start[4] = {0, 0, 0, 1};
    if (_au.empty() && _strip >= 0 && _strip < kStripsMost) {
      const uint8_t tag[11] = {0, 0, 0, 1, 0x7C, 0x01, uint8_t(0x80 | _strip), uint8_t(0x80 | _strip_last),
                               uint8_t(0x80 | _strip_overlap), uint8_t(0x80 | (_counter & 127)), uint8_t(0x80 | ((_counter >> 7) & 127))};
      _au.insert(_au.end(), tag, tag + sizeof tag);
    }
    _au.insert(_au.end(), start, start + 4);
    _au.insert(_au.end(), u, u + len);
    if (slice) _has_slice = true;
    if (type >= 16 && type <= 23) _key = true;
    if (type == 32) _sets = true;
  }

  // A picture is handed on once it has a slice; parameter sets alone wait for theirs.
  void flush() {
    if (!_has_slice) return;
    if (_key && _sets) _open = true;
    if (_key && _sets && !_hurt) _held = 0;                       // a whole keyframe: good again
    else if (_hurt && hold && !_held && _since >= kHold) _held = kHold;  // this one, and what builds on it
    if (!_held) _since++;
    else _since = 0;
    if (_open && !_held) _sink(_au.data(), _au.size(), _key);
    else if (_held) _held--;
    _au.clear();
    _has_slice = _key = _sets = false;
    report();
  }
  void hurt() { _hurt = true; }
 public:
  // Hand pictures on without waiting for a keyframe: for a decoder that has one from before.
  void begin() { _open = true; }
 private:
  void report() {
    if (_hurt && _open && _damaged) _damaged();
    _hurt = false;
  }

  Sink _sink;
  std::function<void()> _damaged;
  size_t _want = 0;
  bool _hurt = false;
  int _held = 0, _since = kHold;  // (pictures still to hold back, and handed on since the last hold)
  std::vector<uint8_t> _in, _au, _rec;  // (_rec: the record being made, from its header)
  std::vector<std::vector<uint8_t>> _had = std::vector<std::vector<uint8_t>>(12);  // the last slices' beginnings
  size_t _next = 0;
  size_t _from = 0;
  int _counter = -1, _strip = -1, _strip_last = 0, _strip_overlap = 0;
  bool _started = false, _has_slice = false, _key = false, _sets = false, _open = false;
};

}  // namespace ar8030
