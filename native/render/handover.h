// fpvDROID screen: the picture on its way from the decode thread to the render thread (screen.h), row by row. No GL
// in it (kp_screen_tests).
#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "latency.h"
#include "shown_picture.h"
#include "video.h"

namespace kp {

// Rows [lo, hi) of a picture.
struct Rows {
  int lo = 0, hi = 0;
  bool empty() const { return lo >= hi; }
};

// The rows that changed since a look, as at most two stretches that do not touch. With strips a render thread that is
// one strip behind finds the end of one picture and the start of the next: two strips. As one stretch, from the first
// row to the last, that was the whole picture sent to the GPU and drawn again, and it took so long that the next look
// found several strips as well: so went, while recording, 27 to 32 % of a Pixel 8 Pro's HDZero pictures and 72 % of
// an LG G7's with both antennas (2026-12-16). MEASURED on the G7's GPU, 720p60 off screen (2026-12-23): such a look
// 9.6 ms on a fast core and 18 on a slow one, the two strips alone 3.5 and 4.0.
struct ChangedRows {
  std::array<Rows, 2> part{};  // empty ones are not in use

  // Rows r changed too. The rows that count as changed by it: r, or all h of the picture where r would be a third
  // stretch (rows were left out between: with the Hide off HDZero passes over a strip that is mostly noise).
  Rows add(Rows r, int h) {
    const Rows came = r;
    for (Rows &p : part) {
      if (p.empty() || r.lo > p.hi || p.lo > r.hi) continue;
      r = {std::min(r.lo, p.lo), std::max(r.hi, p.hi)};
      p = {};
    }
    for (Rows &p : part)
      if (p.empty()) {
        p = r;
        return came;
      }
    part = {Rows{0, h}, Rows{}};
    return part[0];
  }
  bool any() const { return !part[0].empty() || !part[1].empty(); }
  bool all(int h) const {
    return std::any_of(part.begin(), part.end(), [h](const Rows &p) { return p.lo == 0 && p.hi == h; });
  }
};

// What came between two looks of the render thread.
struct NewRows {
  ChangedRows rows;     // none: nothing came
  NewLines lines;       // ... and when what is in them was taken, each frame a part (latency.h)
  double posted_t = 0;  // when the first of it was handed over
  double newest_t = 0;  // when the newest of its lines was taken (LineTimes, steady clock, s; 0: not known)
  bool whole = false;   // a picture that came as one frame among it, not strips alone
};

// The render thread's side: the picture, whole, and what of it is new since the look before.
struct TakenPicture {
  std::vector<uint8_t> rgbx;  // width x height x 4 bytes, row 0 first; none: no picture
  int width = 0, height = 0;
  NewRows came;
  ShownCopies copies;  // which of the lines in the texture after this are the DVR's to copy now
  std::shared_ptr<const PictureLayer> layer;  // what lies over the picture (Frame::layer)
};

// The decode thread's side, and the step across. The caller holds one lock around each call. Frames' rows are written
// here, and the render thread's look takes them over into a picture of its own, to work on with the lock let go. A row
// in here is good from the frame that brings it to the look that takes it, no longer.
class PictureHandover {
public:
  // A frame's new rows (all of them, or a strip's: Frame::y0, y1). now: the steady clock, s. When they finish a
  // picture, its number (ShownRows: the DVR finds the copy made of it on the GPU by that); else 0.
  uint64_t post(const Frame &f, double now) {
    if (f.width != _w || f.height != _h) {  // another shape: black until its rows come
      clear();
      _w = f.width;
      _h = f.height;
      _rgbx.assign(static_cast<size_t>(_w) * _h * 4, 0);
      _came.rows.add({0, _h}, _h);
    }
    if (_came.posted_t <= 0) _came.posted_t = now;
    const Rows r = _came.rows.add({f.y0, f.y1}, _h);
    f.copy_rows(_rgbx.data(), r.lo, r.hi);
    const bool top = f.y0 == 0, bottom = f.finished();
    if (top && bottom) _came.whole = true;
    if (f.times.t_last > _came.newest_t) _came.newest_t = f.times.t_last;
    if (const auto [first, last] = f.times; last > 0)
      _came.lines.add({top ? first : 0, bottom ? last : 0, {{first, static_cast<float>((now - last) * 1e3)}}});
    _layer = f.layer;
    return _shown.post(f.y0, f.y1, f.height);
  }

  // What came since the last look.
  const NewRows &came() const { return _came; }

  // The render thread's look: that goes over into its picture.
  void take(TakenPicture &t) {
    t.layer = _layer;
    t.copies = {};
    t.came = std::exchange(_came, {});
    if (!t.came.rows.any()) return;
    t.width = _w;
    t.height = _h;
    t.rgbx.resize(_rgbx.size());  // (it had another size only where every row of this one is new)
    if (t.came.rows.all(_h)) {
      t.rgbx.swap(_rgbx);
    } else {
      const size_t stride = static_cast<size_t>(_w) * 4;
      for (const Rows &r : t.came.rows.part)
        std::copy_n(_rgbx.data() + r.lo * stride, (r.hi - r.lo) * stride, t.rgbx.data() + r.lo * stride);
    }
    t.copies = _shown.take();
  }

  // No picture any more: what came is not shown, and the next frame's rows do not land on it.
  void clear() {
    _came = {};
    _w = _h = 0;
    _shown.clear();
    _layer.reset();
  }

private:
  std::vector<uint8_t> _rgbx;
  int _w = 0, _h = 0;
  NewRows _came;
  ShownRows _shown;  // whose lines they are, picture by picture
  std::shared_ptr<const PictureLayer> _layer;
};

}  // namespace kp
