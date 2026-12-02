// fpvDROID radio: how keenly, and on which cores, the OS runs the radio's own threads.
#pragma once

namespace kp {

// The nice values the radio's threads ask for:
//  - the USB stream thread, the highest short of real time (kepyur's, since its loaded Quest 3S missed the chip's
//    deadlines): it only copies, but while it waits for a core the chip's bulk-IN ring runs dry (256 transfers at
//    40 MS/s are ~10 ms) and banks are dropped;
//  - the DSP and decode threads, which must keep up.
constexpr int kNiceStream = -19, kNiceProcessing = -10;

// Raise the calling thread's priority to `nice`. Best effort: logs what the OS allowed.
void boost_thread(const char *what, int nice);

// Keep the calling processing thread off the slowest cores: all but the slowest kind, on a chip with faster ones,
// so long as at least two are left. Left to itself, Android now and then runs a thread that is busy half the time
// on a little core (a Pixel 8 Pro's Cortex-A510s, about a third the speed of its A715s): the decode thread was
// there 7 % of its time, falling behind each time, and its queue overflowed in bursts with the thread at half
// load. on = false: left to the OS, and the log says so (Radio::set_fast_cores). Linux and Android only.
void keep_off_slow_cores(const char *what, bool on = true);

}  // namespace kp
