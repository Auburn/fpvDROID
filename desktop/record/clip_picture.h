// fpvDROID desktop: a decoder's picture made into the encoder's: R G B X to NV12, BT.601 (or BT.709) in the limited
// range. Across, the decoder's samples are resampled to the width that makes the clip's pixels square (Lanczos-3, as on
// the phone: native/render/dvr_resample.h, whose weights these are); the lines stay as they are. HDZero's OSD is laid
// on after the resize, stretched over all of the picture (its hard edges would ring in the Lanczos kernel).
#pragma once
#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#include "picture_layer.h"

namespace kp::desk {

class ClipPicture {
public:
  // in: the decoder's pictures; out: the clip's, even both ways and no taller. Lines that are too many are left out at
  // the top and the bottom alike.
  ClipPicture(int in_w, int in_h, int out_w, int out_h, bool bt709 = false);
  // Can a picture so wide be made so wide (3/4 to 4 times: what the kernel fits)?
  static bool takes(int in_w, int out_w);
  // layer: what lies over the picture (null: nothing). nv12: out_w x out_h, a line of luma out_w bytes long.
  void make(const uint8_t *rgbx, const std::shared_ptr<const PictureLayer> &layer, uint8_t *nv12);

private:
  static constexpr int kTaps = 8, kPad = 16;  // kPad: the samples kept beside a line, its edge's repeated
  using Line = std::vector<int16_t>;          // kPad, the line, kPad
  struct Rgb {
    std::array<Line, 3> c;
  };
  struct Taps {
    int first = 0;  // the input sample of weight[0]
    std::array<int16_t, kTaps> weight{};  // 1 << kShift in all
  };
  static constexpr int kShift = 14;

  void line(const uint8_t *rgbx, int row, Rgb &out);
  void take_layer(const PictureLayer &l);
  void lay_on(int row, Rgb &line) const;

  const int _in_w, _in_h, _out_w, _out_h, _first_row;
  const bool _bt709;
  std::vector<Taps> _taps;  // one an output column; empty: the width stays
  Rgb _in, _two[2];         // the input line in hand; two of the clip's lines ...
  std::array<std::vector<uint16_t>, 3> _sums;  // ... and those together, for their colour
  // The layer, and how it falls on the clip's pixels
  std::shared_ptr<const PictureLayer> _layer;
  uint64_t _seen = 0;
  int _layer_w = 0, _layer_h = 0;
  std::vector<uint8_t> _layer_px;   // its pixels as last taken
  struct Between {
    int at = 0;      // the first of the two layer pixels ...
    int second = 0;  // ... and how much of the one after it, in 256ths
  };
  std::vector<Between> _across, _down;       // for each of the clip's columns; for each of the picture's lines
  // The layer at the clip's width and the picture's lines: R, G, B (times alpha), alpha
  std::array<std::vector<int16_t>, 4> _laid;
  struct Span {
    int from = 0, to = 0;  // the columns of a line where the layer has something
  };
  std::vector<Span> _spans;
};

}  // namespace kp::desk
