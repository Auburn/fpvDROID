// fpvDROID radio: Blind spot repair (the Signal tab's setting): the adapter's DC filter undone on the watched
// stream (dsp/dc_restore.h has what the filter does to a picture, and the undoing). What is the radio's about it:
//  - Where. Two antennas combined: on their sum, by one stage. The chip's filter is linear and as good as the same
//    on both paths, and the weights hardly move within its few microseconds. That is half the work, and a middling
//    signal is strong enough for the undoing once it is combined where neither path is (sync SNR of one such
//    recording 40 -> 53 dB, its bands gone). MEASURED against a stream that never went through such a filter (a
//    simulated one, 4.8 and 7.4 us long on the two paths, laid over a strong recording), behind the discriminator:
//    3.0 kHz rms off, 3.8 with each path repaired by itself, 36 with neither. Each path by a stage of its own,
//    ahead of the combiner, where that cannot be: in Best, which goes from one path to the other, and while the
//    stream is at the receiver's ceiling, where a path's samples are cut off, which is mended by that path's own
//    limits; and for kCeilingMs after. (Each change between the two has the stages start afresh, and the mean eased in
//    again over half a second. Taken for clear of the ceiling as soon as it was 2 dB under, a stream of 700 counts that
//    swung by 2 dB twice a second was hardly repaired at all.)
//  - Whether. The setting, and the debug switch (KP_DC: off leaves the filter as it is whatever the setting
//    says, to see what undoing it does); and only where the chip's DC point is near enough the carrier for its
//    stripes to be in the picture (DcRestore::kNearHz: always at 20 MS/s, at 40 MS/s without off-centre tuning).
//    Not on a USB 2 link's folded stream (dsp/unfold.h): it would lift what is folded onto the DC. Taken up with the
//    next bank: no retune.
//  - A new stream (another carrier or rate, a watch started again) has the stages start afresh. What they have
//    measured of the adapter, its time constant at each gain, stays: they are the process's, like the Radio.
//  - The gain. The chip's filter is not as long at every gain, and each stage keeps what it measured at each one
//    (DcRestore::at_gain). They are told the gain each bank was taken at, as the chip stamps it (GainControl::bank_db;
//    while a change is under way, the gain before it), whether they are at work or not.
//  - The log, every kLookMs while at work, by path A's stage (or the sum's): the time constant, once a measurement
//    has moved it by a twentieth; the chip's gain stepping (its own control, KP_APP_GAIN=0: the stage stands aside
//    meanwhile) and keeping still again; and a signal too strong for the adapter: over half of the samples clipped
//    since the last look, until it is under a tenth.
//
// The setting and the debug switch are for any thread; the rest is the DSP thread's. The clock is the caller's, in
// ms of one steady clock.
#pragma once
#include <atomic>
#include <complex>
#include <cstdint>
#include <vector>

#include "bank_holes.h"
#include "dc_restore.h"

namespace kp {

using cf = std::complex<float>;

class BlindSpotRepair {
public:
  static constexpr int64_t kLookMs = 2000;  // the stages' numbers are looked at this often, for the log
  static constexpr int64_t kCeilingMs = 10000;  // the receiver's ceiling is taken to be near for this long

  // ---- any thread
  // The setting (on, unless a phone short of processing does without), and the debug switch.
  void set_wanted(bool on) { _wanted.store(on, std::memory_order_relaxed); }
  void set_allowed(bool on) { _allowed.store(on, std::memory_order_relaxed); }

  // Whether the adapter's filter is one this can undo (Radio::open, before the receiver starts).
  void set_adapter(bool repairable) { _repairable.store(repairable, std::memory_order_relaxed); }

  // ---- the DSP thread
  // The next bank is of a new stream.
  void new_stream() { _at = At::None, _ceiling_ms = -kCeilingMs; }
  // Where a bank is repaired: nowhere, on each antenna's samples as they came, or on the two antennas' sum.
  enum class At { None, Paths, Sum };
  // The stream a bank is of: its rate; the carrier's offset from the hardware centre, which is the chip's DC point (Hz);
  // whether both antennas are combined in it (not in Best); and whether it is at the receiver's ceiling.
  struct Stream {
    double fs, shift_hz;
    bool combined, at_ceiling;
  };
  // The next watched bank, taken at t_ms: where it is to be repaired, for a caller that has to know before it lays the
  // samples out. A change has the stages start afresh.
  At next(const Stream &s, int64_t t_ms);
  // The gain it was taken at (dB), whether it is repaired or not.
  void at_gain(double db);
  // Its samples, where next() said, in place: path A's, and path B's where both antennas are in use (null: A alone), or
  // the sum (b null). holes: what stands in the place of the quarters that never came is left as it is, and the stages do
  // not see it.
  void run(std::vector<cf> &a, std::vector<cf> *b, BankHoles holes);

private:
  void log_news(const DcRestore::Stats &s);

  std::atomic<bool> _wanted{true}, _allowed{true}, _repairable{true};
  DcRestore _path[2];     // path A's (or the sum's), path B's
  At _at = At::None;      // where the last bank was repaired
  int64_t _ceiling_ms = -kCeilingMs;  // when the stream was last at the receiver's ceiling
  double _gain_db = -1;   // the gain the stages were last told of
  // what the log has said
  int64_t _look_ms = 0;   // when the stages' numbers were last looked at
  double _tau_us = DcRestore::kTauS * 1e6;  // the time constant as last logged (or as taken up at a change of gain)
  uint64_t _seen = 0, _clipped = 0;         // path A's samples seen and clipped as of the last look
  bool _overload = false, _stepping = false;
};

}  // namespace kp
