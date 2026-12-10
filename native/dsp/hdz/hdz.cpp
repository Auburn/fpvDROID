#include "hdz.h"

#include <algorithm>

#include "blocks.h"

namespace hdz {

Decoder::Decoder(Options o)
    : fe_(o.offset_hz, o.avg_cycles, o.antennas, o.band),
      rgbx_(size_t(MAX_W) * MAX_H * 4),
      held_(o.hide > 0 ? size_t(MAX_ROWS) * (MAX_W / 8) : 0),
      hide_(o.hide),
      on_cells_([this](const uint8_t *cells, size_t n, const Mode &mode, int, int) {  // (no strips: whole frames)
        const Hide hide{held_.data(), hide_};
        if (hide_ > 0 && &mode != shown_) std::fill(held_.begin(), held_.end(), kHideFrames);  // nothing before it
        shown_ = &mode;
        decode_frame(mode, cells, n, rgbx_.data(), &prof_, hide_ > 0 ? &hide : nullptr);
        (*on_frame_)(rgbx_.data(), mode);
      }) {
  fe_.set_doubt(o.hide > 0);
}

void Decoder::push(const int16_t *iq, size_t pairs, const FrameFn &on_frame, const int16_t *iq_b) {
  on_frame_ = &on_frame;
  fe_.push(iq, pairs, on_cells_, iq_b);
}

Profile Decoder::profile() const {
  Profile p = fe_.profile();
  p.blocks = prof_.blocks, p.colour = prof_.colour;
  return p;
}

}  // namespace hdz
