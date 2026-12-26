// fpvDROID desktop, Linux: what has to be drawn of a window whose buffers go round. EGL hands out one that was on the
// screen some presents ago (EGL_EXT_buffer_age says how many): beside what is new now, what was new in the presents
// since then is missing in it.
#pragma once
#include <array>
#include <cstdint>

#include "layout.h"

namespace kp::desk {

// Parts of the window, in pixels, none of them over another: each pixel is drawn once.
struct Parts {
  static constexpr int kMost = 24;  // beyond that, one rectangle around them all
  bool all = false;
  int n = 0;
  std::array<RectI, kMost> r;

  void add(RectI o) {
    if (all || o.empty()) return;
    const auto area = [](const RectI &a) { return int64_t{a.width()} * a.height(); };
    for (int i = 0; i < n;) {
      const RectI both = r[i].with(o);
      if (r[i].cut(o).empty() && area(both) > area(r[i]) + area(o)) {
        i++;
        continue;
      }
      o = both;  // larger now: it may reach others that were clear of it
      r[i] = r[--n];
      i = 0;
    }
    if (n == kMost) {
      while (n > 0) o = o.with(r[--n]);
    }
    r[n++] = o;
  }
  void add(const Parts &o) {
    all = all || o.all;
    for (int i = 0; i < o.n; i++) add(o.r[i]);
  }
};

class PartsHistory {
public:
  // A present that changes `fresh`, into a buffer that was presented `age` presents ago (0: nobody knows what is in
  // it): what is to be drawn there.
  Parts to_draw(const Parts &fresh, int age) {
    _of[++_presents % _of.size()] = fresh;
    Parts p = fresh;
    if (age <= 0 || static_cast<uint64_t>(age) >= _presents || age > static_cast<int>(_of.size())) p.all = true;
    for (int i = 1; i < age && !p.all; i++) p.add(_of[(_presents - i) % _of.size()]);
    return p;
  }
  void forget() { _presents = 0; }  // no buffer from before is of use

private:
  std::array<Parts, 8> _of;  // of the latest presents, by their number
  uint64_t _presents = 0;
};

}  // namespace kp::desk
