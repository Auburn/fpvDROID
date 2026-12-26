// fpvDROID radio: the Radio's analog watch, on the DSP thread: a watched bank's two antennas unpacked (laid out whole,
// or fetched by the combiner from the bank's words), read for the gain (analog_gain.h, gain_control.h), repaired
// (blind_spot_repair.h), combined (combine.h) and on to the watch's decoder (analog_watch.h); and its live SNR
// (live_snr.h). What the two systems' watches share (the bank's test, a restarted stream, the gain's write, the debug
// recording, the lost blocks) is radio.cpp's, but for a bank's path unpacked whole (unpack: here with the unpacking
// they share); HDZero's half is radio_hdz.cpp.
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

#include "bank_paths.h"
#include "log.h"
#include "radio.h"
#include "receiver.h"
#include "unfold.h"

namespace kp {

// One path's samples out of a bank's 64-bit words, laid out whole (unpack_words).
void Radio::unpack(const Bank &b, Path path, std::vector<cf> &out) {
  const size_t ns = b.data.size() / 8;
  out.resize(ns);
  unpack_path(path, b.data.data(), ns, out.data());
}

// The watched stream read for its level (GainControl): the bank's path A, and its path B when both antennas are in use
// (they share the gain); and the repair told the gain the bank was taken at.
void Radio::watch_gain(const Bank &b, int64_t t_ms) {
  const size_t ns = b.data.size() / 8;
  const auto la = LevelReading::look_at(kPathA, b.data.data(), ns), lb = LevelReading::look_at(kPathB, b.data.data(), ns);
  const bool changed = _gain.watch(b.seen(), la, both_paths() ? &lb : nullptr, t_ms);
  _repair.at_gain(_gain.bank_db());
  if (!changed) return;
  const double before = _gain.asked_db();
  const double db = write_watch_gain();
  if (_gain.held())
    KP_LOGI("radio: gain to %.0f dB, held there: %.0f MS/s with the carrier %.1f MHz off the stream's centre", db,
            b.fs / 1e6, b.shift_hz / 1e6);
  else
    KP_LOGI("radio: gain to %.0f dB: the stream %s (size %.0f counts)", db,
            db < before ? "is at the receiver's ceiling" : "has room for more", _gain.size());
}

// One bank of a watch: both antennas' samples in, one stream of them on to the watch's decoder.
void Radio::handle_watch(Bank &b, bool counted) {
  if (!b.tuned_to(_req_hz, wsdr::Receiver::rate_of(_req_rate))) return;  // (the rate: a fallback's change of it)
  const int64_t t = now_ms();
  const BankOrder::Step step = watch_step(b);
  if (counted) count_test(b, step);
  // the decoder for this stream, and whether 40 MS/s is holding up (a restart now, blocks lost lately)
  bool give_up = false;
  StreamCut cut;
  if (!_analog || b.fs != _analog->setup().fs || b.shift_hz != _analog->setup().shift_hz) new_analog_watch(b);
  else if (step.restarted) give_up = stream_restarted(step, b.fs, t);
  else cut.lost = lost_samples(step.missing, b);
  if (give_up || blocks_lost(b, t)) {
    fall_back(_req_hz);
    return;
  }
  // After a restart, or banks lost on the way here, this bank does not follow on from the last one. Banks lost the
  // decoder runs on over; anything else is a gap, whose frames are torn.
  cut.gap = !step.follows() && !cut.lost;
  record_bank(b);
  take_diversity(b);
  if (!step.follows()) _combiner.cut();  // (it must not delay a path with samples from before the hole)
  // The stream for the discriminator, into _iq. What changes a path ahead of the combiner has the paths laid out
  // whole first: the repair of each path, the noise for a bank's holes. The rest of the time the combiner takes both
  // paths from the bank's words itself.
  using At = BlindSpotRepair::At;
  const At repair = _repair.next({b.fs, b.shift_hz, _bank_diversity == Diversity::Combine, _gain.at_ceiling()}, t);
  if (both_paths() && repair != At::Paths && !b.holes)
    watch_from_words(b, repair, t);
  else
    watch_laid_out(b, repair, t);
  if (repair == At::Sum) _repair.run(_iq.iq, nullptr, b.holes);
  note_combiner(b.fs, t);
  _analog->bank(_iq, cut, b.holes, b.t_sampled);
  if (!b.holes) measure_snr(b, t);  // (the picture's samples go first)
}

// The bank as antenna A had it, without combining, for the live SNR. (Not of a USB 2 link's folded stream: it has no band
// beside the carrier to read the noise in.)
void Radio::measure_snr(const Bank &b, int64_t t_ms) {
  if (b.fs == Unfolder::kFs) return;
  const auto c = _live_snr.bank(b.data.data(), b.data.size() / 8, b.fs, b.shift_hz, t_ms);
  if (!c) return;
  std::lock_guard<std::mutex> l(_m);
  _snr_db = c->snr_db;
  _carrier_hz = c->centre_hz ? b.centre_hz + *c->centre_hz : 0;
}

// Banks of the watch lost on the way here (BankOrder::Step::missing) as samples of discriminator output, for the
// decoder to run its line grid on over (StreamCut::lost): their frames are whole, the lines they cut into keep the
// picture before. 0: none, or KP_ANALOG_LOST=0 (the stream joined over them as it was before the decoder was told of
// them, for comparing the two on a phone).
uint64_t Radio::lost_samples(uint64_t missing, const Bank &b) const {
  static const bool told = [] {
    const char *e = std::getenv("KP_ANALOG_LOST");
    return !e || std::atoi(e) != 0;
  }();
  // (a bank's number that went back is very many lost: a million is an outage as well, and does not run over)
  return told ? std::min<uint64_t>(missing, 1000000) * _analog->outputs(b.data.size() / 8) : 0;
}

// A watched bank with its paths laid out whole: path A in _iq, path B in _iqb where both antennas are in use, read
// and changed there by what wants them so, and then combined: path B lined up with A, and the two added by the weights
// with the most signal over the noise (Combine) or the cleaner of the two taken (Best), in place of A in _iq. repair:
// where Blind spot repair is at work on this bank (on the sum: when this is done).
//
// A bank with holes (BankHoles: a quarter or two lost on the way, zeros in their place) comes this way too. To the
// gain and the SNR it is a bank lost: what they read of it would be the zeros' as well. The recording has it as it
// came. Then noise goes in the holes, as strong as the rest of the bank, path by path (noise_in_holes), of which the
// repair and the combiner learn nothing, and the decoder is told of the output they reach (Demodulated::holes). Once
// it has its line grid it runs on over them as over a bank lost on the way, the lines they cut into keeping the
// picture before, and the three quarters that came reach the picture. While it acquires it takes the noise as it
// comes, a carrier gone for a moment (FrontEnd::decode). Zeros are a carrier that stands still, a steady level it
// takes for a field's end: told of the holes, with zeros in them it acquired a strong recording wrong (a bank in 37
// holed: 24660 rows hit in 3 s, 3 frames gone; with the noise 530). MEASURED with kp_replay --holes on the phone's
// six recordings, 3 s each, rows that differ from the clean run's (logs/pr132-review rv132an3.sh): fewer than with
// the same banks lost whole and told on five (a bank in 37: 26 to 2408, lost whole 42 to 43988 with 7 frames gone),
// on the sixth, weak and snowy, as good to the eye with every frame there; with the noise taken for samples, 994 to
// 42790 and the decoder's levels jumping.
void Radio::watch_laid_out(const Bank &b, BlindSpotRepair::At repair, int64_t t_ms) {
  std::vector<cf> &iq = _iq.as_floats(b.data.size() / 8);
  unpack(b, kPathA, iq);
  const bool both = both_paths();
  if (both) unpack(b, kPathB, _iqb);
  if (!b.holes) {
    watch_gain(b, t_ms);
  } else {
    noise_in_holes(iq.data(), b.holes, _hole_seed);
    if (both) noise_in_holes(_iqb.data(), b.holes, _hole_seed);
  }
  if (repair == BlindSpotRepair::At::Paths) _repair.run(iq, both ? &_iqb : nullptr, b.holes);
  if (both) {
    _combiner.process(iq.data(), _iqb.data(), std::min(iq.size(), _iqb.size()), b.holes);
    _iq.adapter_lines = false;
  }
}

// A watched bank of both antennas where nothing wants its paths laid out: the combiner has each block of them from
// the bank's words as it gets to it, and makes the same stream of them in _iq, to the bit (or, combining
// for a front end that takes 16-bit floats, in those, but for the rounding). Laid out first, a 40 MS/s bank's two
// paths are 128 KiB of floats that go out to the next cache and come back for the combiner, and Best has seven eighths
// of the path it does not use unpacked for nothing.
void Radio::watch_from_words(const Bank &b, BlindSpotRepair::At repair, int64_t t_ms) {
  const bool halves = _analog->takes_halves() && repair != BlindSpotRepair::At::Sum;  // (its repair counts in 32 bits)
  _combiner.process(b.data.data(), b.data.size() / 8, halves, _iq);
  watch_gain(b, t_ms);
}

// The Diversity setting, taken once for the whole bank: path B's gain watch, its repair and the combiner all go
// by the same. A change starts the combiner afresh.
void Radio::take_diversity(const Bank &b) {
  const Diversity d = _paths >= 2 ? _diversity.load() : Diversity::Off;  // (one antenna's samples: nothing to combine)
  if (d == _bank_diversity) return;
  _bank_diversity = d;
  _combiner.reset(b.stream(), d == Diversity::Best);
  KP_LOGI("radio: video antennas %s", d == Diversity::Combine ? "A + B combined"
                                      : d == Diversity::Best  ? "the cleaner of A and B"
                                                              : "A only");
}

// Once a second: the combiner's numbers for the status.
void Radio::note_combiner(double fs, int64_t t_ms) {
  if (t_ms - _comb_t0_ms < 1000) return;
  _comb_t0_ms = t_ms;
  const bool comb = both_paths();
  ComboStatus cs;
  cs.mode = _bank_diversity;
  if (comb) cs.s = _combiner.take_stats();
  bool news;
  {
    std::lock_guard<std::mutex> l(_m);
    news = comb && (_comb_status.mode == Diversity::Off || cs.s.lag != _comb_status.s.lag ||
                    cs.s.lag_measured != _comb_status.s.lag_measured);
    _comb_status = cs;
  }
  if (news)
    KP_LOGI("radio: antenna B taken as %d samples (%.0f ns) ahead of A, %s", cs.s.lag, cs.s.lag / fs * 1e9,
            cs.s.lag_measured ? "measured" : "none until measured");
}

}  // namespace kp
