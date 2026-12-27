// fpvDROID desktop: what the radio and the screen say of themselves (native/radio's Radio::Status and BandPicture::Look,
// native/render's LatencyStats), in the terms of the app's rules and menu. Plain functions of what they are given.
#pragma once
#include "app/radio_status.h"
#include "app/state.h"
#include "latency.h"
#include "radio.h"

namespace kp::desk {

RadioStatus status_of(const Radio::Status &s);
PictureDelay delay_of(const LatencyStats &s);
Spectrum spectrum_of(const BandPicture::Look &l);

}  // namespace kp::desk
