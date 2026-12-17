#pragma once
#include "video.h"

namespace kp {
// The Radio's PictureKeeper: on the decode thread, a picture shown to the clip being recorded, if one is. shown_id:
// the screen's number for it (Screen::post).
void keep_dvr_picture(const Frame &f, PictureBuffer &picture, uint64_t shown_id);
// What lies over the pictures (Frame::layer: HDZero's OSD) is recorded with them (on by default). Any thread, from the
// next picture.
void record_dvr_layer(bool on);
// The picture goes elsewhere (another channel, a scan, a sweep, a stream test, idle, the radio closed): the clip
// being recorded, or about to be, ends here. Its workers finish what is queued and save it.
void end_dvr_clip();
}
