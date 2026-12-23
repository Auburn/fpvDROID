// fpvDROID radio: one analog watch's decoder. See analog_watch.h.
#include "analog_watch.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ostream>
#include <utility>

#include "radio_clock.h"
#include "thread_load.h"
#include "thread_placement.h"

namespace kp {

using Clock = std::chrono::steady_clock;

AnalogWatch::AnalogWatch(const Setup &setup, const std::atomic<PictureOpts> &picture, FrameGate &gate,
                         std::atomic<uint64_t> &cores_back)
    : _setup(setup), _picture(picture), _gate(gate), _cores_back(cores_back),
      _fe(setup.fs, setup.shift_hz, gate.sink(), setup.opts, picture.load(), gate.keeper()),
      _banks(_fe.outputs(BankHoles::kBank), Backlog::kMostPassing), _blocks(_fe.outputs(BankHoles::kBank)),
      _demod([this] { demod_loop(); }), _decode([this] { decode_loop(); }) {}

AnalogWatch::~AnalogWatch() {
  _stop = true;
  _banks.wake(), _blocks.wake();  // (the demod thread waits at either: for a bank, and for the decoder)
  _demod.join(), _decode.join();
}

void AnalogWatch::bank(IqBlock &iq, const StreamCut &cut, BankHoles holes, double t_sampled) {
  DemodBank b = _banks.blank();
  std::swap(b.iq, iq);
  b.outputs = _fe.outputs(b.iq.size());
  b.cut = cut;
  b.holes = holes;
  b.t_sampled = t_sampled;
  _banks.push(std::move(b));
}

void AnalogWatch::demod_loop() {
  boost_thread("demod");
  CoreKeeper cores("demod", _setup.fast_cores);
  Load load(_load_demod);
  while (!_stop) {
    if (cores.look(load.second() > 0, _banks.behind())) _cores_back++;
    DemodBank bank;
    if (!_banks.pop(bank, kPopMs, _stop)) continue;
    const auto ta = Clock::now();
    _fe.set_picture(_picture.load(std::memory_order_relaxed));  // whatever it is now, bank by bank
    Demodulated b = _blocks.blank();
    _fe.demod(bank.iq, b, bank.cut);
    b.t_end = bank.t_sampled > 0 ? bank.t_sampled - _fe.late_s() : 0;
    bank.holes.runs(bank.iq.size(), [&](size_t from, size_t to, bool hole) {
      if (hole) b.holes.push_back(_fe.reached(from, to));
    });
    _banks.recycle(std::move(bank));
    load.add(since_s(ta));
    _blocks.wait_for_room(_stop);
    _blocks.push(std::move(b));
  }
}

void AnalogWatch::decode_loop() {
  boost_thread("decode");
  CoreKeeper cores("decode", _setup.fast_cores);
  Load load(_load_decode);
  uint64_t frames = 0;  // at the last look
  auto told = Clock::now();
  bool begun = false;  // a block has been decoded: before the first there is no picture that a hole could tear
  while (!_stop) {
    const double dt = load.second();
    if (cores.look(dt > 0, _blocks.behind())) _cores_back++;
    if (dt > 0) {
      const uint64_t now = _fe.stats().frames;
      std::lock_guard<std::mutex> l(_m);
      _fps = static_cast<float>(static_cast<double>(now - std::exchange(frames, now)) / dt);
    }
    if (since_s(told) >= 0.2) {  // (sooner than the load, so that a lock shows; and when nothing comes, too)
      told = Clock::now();
      const DecoderStats s = _fe.stats();
      std::lock_guard<std::mutex> l(_m);
      _video = s;
    }
    Demodulated b;
    if (!_blocks.pop(b, kPopMs, _stop)) continue;
    const auto ta = Clock::now();
    if (std::exchange(begun, true) && _fe.torn_by(b.cut))
      _gate.gap(now_ms());  // the frame this block is in, and the next while it re-phases
    _fe.decode(b);
    _blocks.recycle(std::move(b));
    load.add(since_s(ta));
  }
}

double AnalogWatch::load() const { return std::max(_load_demod.load(), _load_decode.load()); }

AnalogWatch::Status AnalogWatch::status() const {
  Status s;
  s.load_demod = _load_demod, s.load_decode = _load_decode;
  s.dropped_demod = _banks.dropped(), s.dropped_decode = _blocks.dropped();
  std::lock_guard<std::mutex> l(_m);
  s.video = _video;
  s.fps = _fps;
  return s;
}

void AnalogWatch::Status::json(std::ostream &o) const {
  const auto num = [](double v) { return std::isfinite(v) ? v : 0.0; };
  const auto yes = [](bool b) { return b ? "true" : "false"; };
  o << ",\"decode_load\":" << num(std::max(load_demod, load_decode)) << ",\"demod_load\":" << num(load_demod);
  // locked: there is a picture. Most lines find their hsync, or the signal is too weak for that and the decoder
  // holds its grid by the fold of the lines (holding; lock is then the few lines that still find theirs).
  o << ",\"video\":{\"locked\":" << yes(!video.acquiring && (video.lock_recent > 0.5f || video.holding))
    << ",\"holding\":" << yes(video.holding) << ",\"lock\":" << num(video.lock_recent) << ",\"std\":\"" << video.std_name
    << "\",\"rate\":" << num(video.std_field_hz) << ",\"fps\":" << num(fps)
    << ",\"acquisitions\":" << video.acquisitions << ",\"losses\":" << video.losses
    << ",\"rephases\":" << video.rephases << ",\"colour\":" << yes(video.colour) << "}";
}

std::string AnalogWatch::Status::log() const {
  char s[640];
  const DecoderStats &v = video;
  std::snprintf(s, sizeof s,
                "demod %.0f%% decode %.0f%%, dropped demod %llu decode %llu, %s %s%s lock %.2f fps %.0f, acq %llu lost "
                "%llu rephase %llu, lines lost on the way %llu, level jumps %llu, fields coasted %llu put right %llu, "
                "holds %llu, sync snr %.1f, levels %.2f..%.2f (camera %.2f..%.2f), channel filter %.0f MHz",
                load_demod * 100, load_decode * 100, (unsigned long long)dropped_demod,
                (unsigned long long)dropped_decode, v.std_name, v.colour ? "colour" : "grey", v.holding ? " held" : "",
                v.lock_recent, fps, (unsigned long long)v.acquisitions, (unsigned long long)v.losses,
                (unsigned long long)v.rephases, (unsigned long long)v.lines_lost, (unsigned long long)v.level_jumps,
                (unsigned long long)v.fields_coasted, (unsigned long long)v.starts_put_right,
                (unsigned long long)v.holds, v.sync_snr, v.levels_drawn.black, v.levels_drawn.white,
                v.camera_range.black, v.camera_range.white, v.filter_mhz);
  return s;
}

}  // namespace kp
