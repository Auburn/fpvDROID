// fpvDROID radio: the Radio's analog watch, on the DSP thread: a watched bank's two antennas unpacked (laid out whole,
// or fetched by the combiner from the bank's words), read for the gain (analog_gain.h, gain_control.h), repaired
// (blind_spot_repair.h), combined (combine.h) and through the discriminator on to the decode thread. What the two
// systems' watches share (the bank's test, a restarted stream, the gain's write, the debug recording, the lost
// blocks, the live SNR) is radio.cpp's, but for a bank's path unpacked whole (unpack, path_b: here with the unpacking
// they share), which the debug recording asks for in either; HDZero's half is radio_hdz.cpp.
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

#include "log.h"
#include "radio.h"
#include "receiver.h"
#include "stream88xx.h"

namespace kp {

namespace {
// n of a bank's 64-bit words at p as samples of one path: its I in the 12 bits from kShift up, its Q in the next 12
// (la_i / la_q). (The shift a constant: with it a variable the loop shifts every word once more.)
template <int kShift>
void unpack_words(const uint8_t *p, size_t n, cf *out) {
  for (size_t i = 0; i < n; i++) {
    uint64_t w;
    std::memcpy(&w, p + 8 * i, 8);
    w >>= kShift;
    out[i] = cf(static_cast<float>(wsdr::la_i(w)), static_cast<float>(wsdr::la_q(w)));
  }
}

// The same of path A (0: I [11:0], Q [23:12]) or path B (1: the same 24 bits up, kDmaBothPaths8822b).
void unpack_path(int path, const uint8_t *p, size_t n, cf *out) {
  if (path)
    unpack_words<24>(p, n, out);
  else
    unpack_words<0>(p, n, out);
}

// A watched bank's words as the combiner's two paths (Combiner::Paths): a stretch of a path is unpacked when the
// combiner asks for it. On the way the gain's watch has its samples of each path looked through
// (LevelReading::look): every one of them once and in the bank's order, whatever the combiner asks for twice or not
// at all (in select mode it leaves most of the path it does not use alone).
class BankPaths final : public Combiner::Paths {
public:
  BankPaths(const uint8_t *words, size_t ns) : _words(words), _ns(ns) {}
  void fetch(int path, size_t from, size_t n, cf *out) override {
    unpack_path(path, _words + 8 * from, n, out);
    if (from + n <= _seen[path]) return;  // (looked through before)
    look_up_to(path, from);
    const size_t next = to_look_at(_seen[path]);
    if (next < from + n) LevelReading::look(out + (next - from), from + n - next, _looked[path]);
    _seen[path] = from + n;
  }
  // What the gain's watch reads of a path, once the combiner has had the bank.
  const LevelReading::Looked &looked(int path) {
    look_up_to(path, _ns);
    return _looked[path];
  }

private:
  static constexpr size_t kStride = LevelReading::kStride;
  // The first sample from `at` on that the gain's watch looks at.
  static size_t to_look_at(size_t at) { return (at + kStride - 1) / kStride * kStride; }
  // The path looked through up to sample `to`, where the combiner did not ask for what lies before it: the
  // samples to look at picked out of the words (kSome: those of one of select mode's blocks at a time).
  void look_up_to(int path, size_t to) {
    constexpr size_t kSome = Combiner::kBlock / kStride;
    uint8_t words[8 * kSome];
    float picked[2 * kSome];  // (floats: nothing fills them first, as it would samples)
    cf *const some = reinterpret_cast<cf *>(picked);
    size_t i = to_look_at(_seen[path]);
    while (i < to) {
      size_t k = 0;
      for (; k < kSome && i < to; k++, i += kStride) std::memcpy(words + 8 * k, _words + 8 * i, 8);
      unpack_path(path, words, k, some);
      LevelReading::look(some, k, _looked[path], 1);
    }
    _seen[path] = std::max(_seen[path], to);
  }

  const uint8_t *_words;
  size_t _ns;  // samples in the bank
  LevelReading::Looked _looked[2];
  size_t _seen[2] = {0, 0};  // how far into the bank each path is looked through
};

}  // namespace

// One path's samples out of a bank's 64-bit words, laid out whole (unpack_words). looked: with what the gain's
// watch reads of them (LevelReading::look).
void Radio::unpack(const Bank &b, Path path, std::vector<cf> &out, LevelReading::Looked *looked) {
  const size_t ns = b.data.size() / 8;
  out.resize(ns);
  unpack_path(path, b.data.data(), ns, out.data());
  if (looked) LevelReading::look(out.data(), ns, *looked);
}

// Path B of the bank in hand, unpacked the first time something asks for it (combining, a recording).
std::vector<cf> &Radio::path_b(const Bank &b) {
  if (!_iqb_fresh) {
    unpack(b, kPathB, _iqb);
    _iqb_fresh = true;
  }
  return _iqb;
}

// The watched stream read for its level (GainControl): what was looked through of the bank's path A, and of its
// path B when both antennas are in use (they share the gain; null: A alone).
void Radio::watch_gain(const Bank &b, const LevelReading::Looked &a, const LevelReading::Looked *lb, int64_t t_ms) {
  if (!_gain.watch(b.seen(), a, lb, t_ms)) return;
  const double before = _gain.asked_db();
  const double db = write_watch_gain();
  if (_gain.held())
    KP_LOGI("radio: gain to %.0f dB, held there: %.0f MS/s with the carrier %.1f MHz off the stream's centre", db,
            b.fs / 1e6, b.shift_hz / 1e6);
  else
    KP_LOGI("radio: gain to %.0f dB: the stream %s (size %.0f counts)", db,
            db < before ? "is at the receiver's ceiling" : "has room for more", _gain.size());
}

// One bank of a watch: both antennas' samples in, a block of discriminator output on to the decode thread.
void Radio::handle_watch(Bank &b) {
  double req;
  int req_rate;
  {
    std::lock_guard<std::mutex> l(_m);
    req = _req_hz;
    req_rate = _req_rate;
  }
  if (!b.tuned_to(req, wsdr::Receiver::rate_of(req_rate))) return;  // (the rate: a fallback's change of it)
  const int64_t t = now_ms();
  // the decoder for this stream, and whether 40 MS/s is holding up (a restart now, blocks lost lately)
  bool give_up = false;
  const BankOrder::Step step = _watch_order.next(b.seq, b.gen);
  uint64_t lost = 0;  // samples of discriminator output lost before this bank, for the decoder to run on over
  if (!_fe || b.fs != _fe_fs || b.shift_hz != _fe_shift) new_front_end(b);
  else if (step.restarted) give_up = stream_restarted(b, t);
  else lost = lost_samples(step.missing, b);
  if (give_up || blocks_lost(b, t)) {
    fall_back(req);
    return;
  }
  // After a restart, or banks lost on the way here, this bank does not follow on from the last one. Banks lost the
  // decoder runs on over; anything else is a gap, whose frames are torn.
  const bool cut = !step.follows(), gap = cut && !lost;
  _iqb_fresh = false;
  take_diversity(b.fs);
  if (cut) _combiner.cut();  // (it must not delay a path with samples from before the hole)
  // The stream for the discriminator, into _iq. What reads a path as it came in, or changes it ahead of the
  // combiner, has the paths laid out whole first: the live SNR's spectrum while one is being taken, a recording,
  // the repair, the noise for a bank's holes. The rest of the time the combiner takes both paths from the bank's
  // words itself.
  const bool repair = _repair.wanted(b.shift_hz);
  if (both_paths() && !repair && !snr_due(t) && !_rec.wanted() && !b.holes)
    watch_from_words(b, t);
  else
    watch_laid_out(b, repair, t);
  note_combiner(b.fs, t);
  demod_for_decoder(b, lost, gap);
}

// Banks of the watch lost on the way here (BankOrder::Step::missing) as samples of discriminator output, for the
// decoder to run its line grid on over (FrontEnd::lost): their frames are whole, the lines they cut into keep the
// picture before. 0: none, a longer hole than the decoder is told of (FrontEnd::kLostMostS: no picture to keep), or
// KP_ANALOG_LOST=0 (the stream joined over them as it was before the decoder was told of them, for comparing the two
// on a phone).
uint64_t Radio::lost_samples(uint64_t missing, const Bank &b) const {
  static const bool told = [] {
    const char *e = std::getenv("KP_ANALOG_LOST");
    return !e || std::atoi(e) != 0;
  }();
  const double s = static_cast<double>(missing) * static_cast<double>(b.data.size() / 8) / b.fs;  // the hole, seconds
  return told && s <= FrontEnd::kLostMostS ? static_cast<uint64_t>(std::llround(s * _fe->fs_demod())) : 0;
}

// A watched bank with its paths laid out whole: path A in _iq, path B in _iqb where both antennas are in use, read
// and changed there by what wants them so, and then combined: path B lined up and turned into step with A, and both
// weighted by their SNR (Combine) or the cleaner of the two taken (Best), in place of A in _iq. repair: Blind spot
// repair is at work on this bank.
//
// A bank with holes (BankHoles: a quarter or two lost on the way, zeros in their place) comes this way too. To the
// gain and the SNR it is a bank lost: what they read of it would be the zeros' as well. The recording has it as it
// came. Then noise goes in the holes, as strong as the rest of the bank, path by path (noise_in_holes), and the
// decoder is told of the output they reach (demod_for_decoder: DemodBlock::holes). Once it has its line grid it runs
// on over them as over a bank lost on the way, the lines they cut into keeping the picture before, and the three
// quarters that came reach the picture. While it acquires it takes the noise as it comes, a carrier gone for a moment
// (FrontEnd::decode). Zeros are a carrier that stands still, a steady level it takes for a field's end: told of the
// holes, with zeros in them it acquired a strong recording wrong (a bank in 37 holed: 24660 rows hit in 3 s, 3 frames
// gone; with the noise 530). MEASURED with kp_replay --holes on the phone's six recordings, 3 s each, rows that differ
// from the clean run's (logs/pr132-review rv132an3.sh): fewer than with the same banks lost whole and told on five
// (a bank in 37: 26 to 2408, lost whole 42 to 43988 with 7 frames gone), on the sixth, weak and snowy, as good to
// the eye with every frame there; with the noise taken for samples, 994 to 42790 and the decoder's levels jumping.
void Radio::watch_laid_out(const Bank &b, bool repair, int64_t t_ms) {
  LevelReading::Looked looked[2];
  unpack(b, kPathA, _iq, &looked[kPathA]);
  const bool both = both_paths();
  if (both) {
    unpack(b, kPathB, _iqb, &looked[kPathB]);
    _iqb_fresh = true;
  }
  if (!b.holes) {
    watch_gain(b, looked[kPathA], both ? &looked[kPathB] : nullptr, t_ms);
    measure_snr(_iq, b.fs, b.centre_hz, b.shift_hz, t_ms);  // path A, as without combining
  }
  record_bank(b);
  if (b.holes) {
    noise_in_holes(_iq.data(), b.holes, _hole_seed);
    if (both) noise_in_holes(_iqb.data(), b.holes, _hole_seed);
  }
  // the chip's DC filter undone on each path in use, ahead of the combiner, at the gain the bank was taken at
  _repair.bank({b.fs, b.shift_hz, _gain.bank_db()}, repair, t_ms, _iq, both ? &_iqb : nullptr);
  if (both) _combiner.process(_iq.data(), _iqb.data(), std::min(_iq.size(), _iqb.size()));
}

// A watched bank of both antennas where nothing wants its paths laid out: the combiner has each block of them from
// the bank's words as it gets to it (BankPaths), and makes the same stream of them in _iq, to the bit. Laid out
// first, a 40 MS/s bank's two paths are 128 KiB of floats that go out to the next cache and come back for the
// combiner, and Best has seven eighths of the path it does not use unpacked for nothing. MEASURED on an LG G7 at
// 40 MS/s, the DSP thread's share of its time at work: Combine 0.745 -> 0.731, Best 0.604 -> 0.587.
void Radio::watch_from_words(const Bank &b, int64_t t_ms) {
  const size_t ns = b.data.size() / 8;
  _iq.resize(ns);
  BankPaths paths(b.data.data(), ns);
  _combiner.process(paths, _iq.data(), ns);
  const LevelReading::Looked &a = paths.looked(kPathA);
  watch_gain(b, a, &paths.looked(kPathB), t_ms);
  // (the repair is not at work: its stages are only told the gain)
  _repair.bank({b.fs, b.shift_hz, _gain.bank_db()}, false, t_ms, _iq, nullptr);
}

// The Diversity setting, taken once for the whole bank: path B's gain watch, its repair and the combiner all go
// by the same. A change starts the combiner afresh.
void Radio::take_diversity(double fs) {
  const Diversity d = _diversity.load();
  if (d == _bank_diversity) return;
  _bank_diversity = d;
  _combiner.reset(fs, d == Diversity::Best);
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

// Bank b's stream in _iq through the discriminator (this thread's half of the work), then on to the decode thread,
// with the output its holes reach (DemodBlock::holes). lost: samples of discriminator output lost before it
// (DemodBlock::lost). gap: the frames around this block are torn (FrameGate).
void Radio::demod_for_decoder(const Bank &b, uint64_t lost, bool gap) {
  DemodBlock blk = _decq.blank();
  blk.fe = _fe;
  blk.lost = lost;
  blk.gap = gap;
  blk.t_sampled = b.t_sampled;
  _fe->set_picture(_picture.load(std::memory_order_relaxed));  // whatever set_picture() last said, block by block
  _fe->demod(_iq.data(), _iq.size(), blk.d);
  size_t k = 0;
  b.holes.runs(_iq.size(), [&](size_t from, size_t to, bool hole) {
    if (hole) blk.holes[k++] = _fe->reached(from, to);
  });
  _decq.push(std::move(blk));
}

}  // namespace kp
