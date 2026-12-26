// fpvDROID radio: a MediaTek MT7921AU as the radio's adapter (adapter.h), through BirriaSDR (third_party/birriasdr),
// which runs a program of its own on the chip and has raw I/Q from it over USB 3. What is this chip's:
//  - One antenna: BirriaSDR streams the chip's first receive chain alone, 14 bits of I and of Q. The radio's words hold
//    12: the last two are rounded off. An empty band is 5 counts rms after that, so nothing is lost by it.
//  - 40 MS/s (20 and 10 too, but not for less USB: the chip pads those). USB 3 only.
//  - The centre goes on the 5 MHz grid, as an RTL8812BU's does, though this chip can be tuned to the Hz: the radio's
//    off-centre tuning counts on the one, and has the same reason here. MEASURED (an EDUP AX3000, 2026-12-26): the chip
//    takes out what is within some 80 kHz of its centre (3 dB), a filter of about 2 us. Too short for Blind spot repair
//    (DcRestore::kTauLoS), which stays off.
//  - A retune or a change of gain is written while the stream runs. Neither says at which sample it took effect: the
//    banks of kSettleMs after a retune are dropped, and those of kGainMs after a change of gain carry no gain stamp.
//  - The gain is the low-noise amplifier's step, 0 to 5, some 6 dB each (MEASURED on one transmitter: 12 dB from 5 to 3,
//    12 from 3 to 1). They lie on the radio's scale with the most sensitive at its kTop (30 dB), where a scan is too.
//  - A strong transmitter near makes it mute its I/Q for moments: they are bridged (mute_repair.h).
//  - Samples lost on the way come as a gap of unknown length. How many went is told by the clock, to a bank or so.
#pragma once
#include <memory>

#include "adapter.h"

namespace kp {

// FindAdapter for the MT7921AU. On the bus (fd < 0) it is found before an RTL8812BU; KP_ADAPTER=realtek passes it over.
std::unique_ptr<Adapter> find_mt7921(int fd);

}  // namespace kp
