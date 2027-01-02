#pragma once
#include "picture_adjust.h"
#include "video.h"

namespace kp {
// The Radio's PictureKeeper: on the decode thread, a picture shown to the clip being recorded, if one is. shown_id:
// the screen's number for it (Screen::post).
void keep_dvr_picture(const Frame &f, PictureBuffer &picture, uint64_t shown_id);
// The picture goes elsewhere (another channel, a scan, a sweep, a stream test, idle, the radio closed): the clip
// being recorded, or about to be, ends here. Its workers finish what is queued and save it.
void end_dvr_clip();
// The picture's adjustments (picture_adjust.h), as the screen has them: in the clips from the next picture on.
void set_dvr_adjust(const PictureAdjust &a);
}
