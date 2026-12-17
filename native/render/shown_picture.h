// Whose lines the screen's texture holds, picture by picture (for the DVR: dvr_share.h). No GL in it.
#pragma once
#include <algorithm>
#include <cstdint>

namespace kp {
// Lines [lo, hi) of picture `id`, in the screen's texture. id 0: none.
struct ShownLines {
  uint64_t id = 0;
  int lo = 0, hi = 0;
};
// What the render thread copies for the DVR after one look: the rest of a picture that was finished, then lines of the
// one under way.
struct ShownCopies {
  ShownLines lines[2];
  int count = 0;
};

// Screen::post's count of the pictures, under its lock: the lines as they come, and at each look of the render thread
// (take) which of them are to be copied now. A picture's lines stay in the texture until the next picture's come over
// them from the top. A render thread that looks after every strip therefore copies each picture once, whole, when its
// last strip has come: every copy is time the next strips wait (on the G7, a copy every quarter picture read a
// millisecond more delay than one a picture). One that finds a good part of a picture at one look (kCopiesAPicture)
// is behind, and the next picture's first strips may be in the texture before it sees this one's last: it copies the
// lines of the picture under way too. What the next picture overwrote before a look is left out (ShownLines::lo
// after the last copy's hi), and is little where the screen is only a strip or two behind.
class ShownRows {
public:
  static constexpr int kCopiesAPicture = 4;

  // Lines [lo, hi) of a picture h lines high. The picture's number when they finish it, else 0.
  uint64_t post(int lo, int hi, int h) {
    if (lo == 0) {
      _under_way = {++_count, 0, 0};  // (one left unfinished has no more to copy)
    } else if (!_under_way.id || lo != _under_way.hi) {  // lines are missing: nothing whole until the next picture
      clear();
      return 0;
    }
    _h = h;
    _came += hi - lo;
    _under_way.hi = hi;
    if (hi < h) {
      _over = std::max(_over, hi);
      return 0;
    }
    // (a picture finished before it and not taken yet is gone: this one came over every line of it)
    _finished = _under_way;
    _under_way = {};
    _over = 0;
    return _finished.id;
  }

  ShownCopies take() {
    ShownCopies c;
    const bool behind = _came * kCopiesAPicture >= _h;
    _came = 0;
    if (_finished.id) {
      c.lines[c.count++] = {_finished.id, std::max(_finished.lo, _over), _h};
      _finished = {};
    }
    if (behind && _under_way.id && _under_way.hi > _under_way.lo) {
      c.lines[c.count++] = _under_way;
      _under_way.lo = _under_way.hi;
    }
    return c;
  }
  void clear() { _finished = _under_way = {}; }

private:
  uint64_t _count = 0;   // never set back: a late present cannot pass for a new clip's picture
  int _h = 0;
  ShownLines _under_way;  // the picture whose lines are coming: [lo, hi) of it came and are not taken yet
  ShownLines _finished;   // one all of whose lines have come: those from lo on are not taken yet
  int _over = 0;          // lines [0, _over) are later pictures' since _finished was
  int _came = 0;          // lines that came since the last look
};
}  // namespace kp
