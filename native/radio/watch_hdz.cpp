// fpvDROID radio: its HDZero half, kepyur's (github.com/gilankpam/kepyur, GPL-2.0: native/radio/watch_hdz.cpp) fitted
// to this radio. The watch runs the decoder (dsp/hdz) on five threads after the DSP thread, as there:
//   DSP thread         unpacks each bank (int16 I, Q = the 12-bit value x 16, as the decoder was checked on), the
//                      gain that follows its level, the better antenna (Best), and the resampler (40 -> 27 MS/s)
//   antenna B thread   with Combine: antenna B's delay and resampler; the DSP thread waits for it when its queue is
//                      full (both resamplers must see the same banks)
//   front-end thread   finds and corrects each symbol (FrontEnd::push_sync), kept on the fastest core where one is
//   equalizer thread   each frame's picture stream from the symbols (FrontEnd::equalize), and the data link (OSD)
//   decode thread      the picture stream to a 960 x 720 RGBX frame, with a helper that takes every other row
// No single core keeps up with the whole decoder, and a Quest 3S core at 1.65 GHz not even with the front end and the
// equalizer together (dsp/hdz/README.md). Each queue drops its oldest entry when full, never waits (but B's). The
// threads start with open() and wait while nothing is watched as HDZero.
// And the scan's test of an HDZero channel: 30 ms of samples through a fresh front end; listed if it locks.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

#include "blocks.h"
#include "log.h"
#include "radio.h"
#include "receiver.h"
#include "stream88xx.h"
#include "tables.h"
#include "thread_placement.h"

namespace kp {

namespace {
constexpr double kFs = 40e6;           // HDZero is only ever watched at 40 MS/s
constexpr double kScanCapture = 0.03;  // s of IQ per scan step: the decoder's lock-on reads ~10 ms, then tracks
constexpr int kAvgCycles = 8;          // scattered-pilot cycles the front end's channel estimate averages
// When a frame's lines were taken, from the bank whose symbols completed it: its last picture symbol came a few
// symbols before the frame's end, and the equalizer waits for half its channel window after that (FrontEnd look_);
// its first, the picture's 406 symbols before that. For the screen's latency (render/latency.h).
constexpr double kSymS = double(hdz::T) / 27e6;
constexpr double kLastLineAgoS = (4 * kAvgCycles / 2 - 1 + 3) * kSymS;
constexpr double kPictureS = (hdz::FRAME - 17 - 3) * kSymS;

double since_s(std::chrono::steady_clock::time_point t) {
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count();
}

// One bank of 64-bit words -> int16 I, Q of path A (and of path B: its 12-bit values 24 bits up, kDmaBothPaths8822b),
// the 12-bit value x 16 as .cs16 recordings have it.
void unpack16(const std::vector<uint8_t> &data, std::vector<int16_t> &a, std::vector<int16_t> *b) {
  const size_t ns = data.size() / 8;
  a.resize(2 * ns);
  if (b) b->resize(2 * ns);
  const uint8_t *p = data.data();
  for (size_t i = 0; i < ns; i++) {
    uint64_t w;
    std::memcpy(&w, p + 8 * i, 8);
    a[2 * i] = static_cast<int16_t>(wsdr::la_i(w) * 16);
    a[2 * i + 1] = static_cast<int16_t>(wsdr::la_q(w) * 16);
    if (b) {
      (*b)[2 * i] = static_cast<int16_t>(wsdr::la_i(w >> 24) * 16);
      (*b)[2 * i + 1] = static_cast<int16_t>(wsdr::la_q(w >> 24) * 16);
    }
  }
}
}  // namespace

void Radio::start_hdz() {
  _fdropped = 0;
  _edropped = 0;
  _hddropped = 0;
  {
    std::lock_guard<std::mutex> l(_bm);
    _b_quit = false;
  }
  _dsp_b = std::thread([this] { resample_b_loop(); });
  _frontend = std::thread([this] { frontend_loop(); });
  _equalizer = std::thread([this] { equalize_loop(); });
  _hdecoder = std::thread([this] { decode_hdz_loop(); });
}

void Radio::stop_hdz() {
  {
    std::lock_guard<std::mutex> l(_bm);
    _b_quit = true;
  }
  _bcv.notify_all();
  if (_dsp_b.joinable()) _dsp_b.join();
  _fqcv.notify_all();
  if (_frontend.joinable()) _frontend.join();
  _eqcv.notify_all();
  if (_equalizer.joinable()) _equalizer.join();
  _hdqcv.notify_all();
  if (_hdecoder.joinable()) _hdecoder.join();
  reset_hdz();
}

// A mode change: what is on its way through the pipeline is of the watch before.
void Radio::reset_hdz() {
  _rs.reset();
  _hdz_live = false;
  _lv_power = _lv_power_b = 0;
  _lv_samples = 0;
  {
    std::scoped_lock l(_bm, _fqm);
    for (auto &f : _bq) _bpool.push_back(std::move(f.iq_b)), recycle(f);
    _bq.clear();
    for (auto &f : _fq) recycle(f);
    _fq.clear();
  }
  {
    std::lock_guard<std::mutex> l(_eqm);
    for (auto &e : _eq) _epool.push_back(std::move(e.syms));
    _eq.clear();
  }
  std::lock_guard<std::mutex> l(_hdqm);
  for (auto &c : _hdq) _hdpool.push_back(std::move(c.cells));
  _hdq.clear();
}

// DSP thread: a new HDZero watch, before its tune.
void Radio::begin_watch_hdz() {
  reset_hdz();
  _hdz_live = true;
  _hgain = HdzGain(_gain_max);
  std::lock_guard<std::mutex> l(_m);
  _hstat = {};
  _hfps = 0;
  _last_frame_ms = -1;
  _osd = {}, _osd_gen++;
  _level_rms = _level_a = _level_b = 0;
  _hdz_gain_db = _gain.automatic() ? _hgain.gain() : _gain.asked_db();
}

// One bank of an HDZero watch: unpacked, the gain, the antenna, resampled, on to the front end.
void Radio::handle_watch_hdz(Bank &b) {
  double req;
  {
    std::lock_guard<std::mutex> l(_m);
    req = _req_hz;
  }
  if (std::fabs(b.centre_hz + b.shift_hz - req) > 1e3 || b.fs != kFs) return;  // a bank from before the retune
  const Diversity div = _diversity.load();
  if (!_rs || b.shift_hz != _rs_shift || div != _hdz_div) {
    // a new watch, or the antennas asked for changed (that takes a new front end: it re-locks within a frame or two)
    _rs = std::make_unique<hdz::Resampler>(b.shift_hz);
    _rs_shift = b.shift_hz;
    _hdz_div = div;
    _watch_id++;
    const bool asked = div != Diversity::Off;
    _two = div == Diversity::Combine && _paths >= 2;
    _best = div == Diversity::Best && _paths >= 2;
    if (asked && !_two && !_best) KP_LOGW("radio: HDZero on one antenna (the adapter has one path)");
    _hdz_ants = _two || _best ? 2 : 1;
    if (_two) _rs->remove_dc();  // both antennas' offsets out (resample.h); B's in resample_b_loop
    _sel = hdz::AntennaSelect();
    _fe_locked = false, _fe_reading = 0;
    _ant_active = _best ? 0 : -1;
    _lv_power = _lv_power_b = 0;
    _lv_samples = 0;
    KP_LOGI("radio: HDZero, carrier at %+.3f MHz of the centre %.1f MHz, %s", b.shift_hz / 1e6, b.centre_hz / 1e6,
            _two ? "two antennas, combined" : _best ? "two antennas, the better one at a time" : "one antenna");
  } else if (b.gen != _hdz_gen) {
    // the same settings: the front end is kept, and re-locks onto the restarted stream within a frame
    std::string why;
    if (_rx) why = _rx->status().last_fault;
    KP_LOGW("radio: stream restarted (gen %u, %s), HDZero front end keeps going", b.gen, why.c_str());
  }
  _hdz_gen = b.gen;
  const bool both = _two || _best;
  unpack16(b.data, _hiq, both ? &_hiq_b : nullptr);
  if (_rec.wanted()) {  // the debug recording, in its own form (as the analog watch writes it)
    unpack(b, kPathA, _iq);
    _iqb_fresh = false;
    _rec.bank({b.fs, b.centre_hz, b.shift_hz, _hdz_gain_db}, _iq,
              [&]() -> const std::vector<cf> & { return path_b(b); });
  }
  hdz_gain_bank(b.fs);
  if (_best) {  // one antenna from here on: the one in use, as the front end reads it now (select.h)
    _sel.process(_hiq.data(), _hiq_b.data(), _hiq.size() / 2, _fe_locked, _fe_reading);
    _ant_active = _sel.active();
  }
  std::vector<std::complex<float>> y;
  {
    std::lock_guard<std::mutex> l(_fqm);
    if (!_fpool.empty()) {
      y = std::move(_fpool.back());
      _fpool.pop_back();
    }
  }
  const size_t pairs = _hiq.size() / 2;
  y.resize(pairs * hdz::Resampler::UP / hdz::Resampler::DOWN + 2);
  y.resize(_rs->process(_hiq.data(), pairs, y.data()));
  FBlock blk{std::move(y), {}, {}, _watch_id, _rs_shift, b.t_sampled};
  if (_two) {  // on to antenna B's resampler (resample_b_loop), which queues it for the front end
    {
      std::unique_lock<std::mutex> l(_bm);
      _bcv.wait(l, [&] { return _bq.size() < kBQueue || _stop; });
      blk.iq_b = std::move(_hiq_b);
      if (!_bpool.empty()) {
        _hiq_b = std::move(_bpool.back());
        _bpool.pop_back();
      }
      _bq.push_back(std::move(blk));
    }
    _bcv.notify_all();
    return;
  }
  queue_block(blk);
}

void Radio::queue_block(FBlock &blk) {
  {
    std::lock_guard<std::mutex> l(_fqm);
    if (_fq.size() >= kFrontEndQueue) {  // the front end is behind: drop the oldest block (it re-locks), never wait
      recycle(_fq.front());
      _fq.pop_front();
      _fdropped++;
    }
    _fq.push_back(std::move(blk));
  }
  _fqcv.notify_one();
}

void Radio::recycle(FBlock &f) {
  if (_fpool.size() >= 2 * kFrontEndQueue) return;
  _fpool.push_back(std::move(f.y));
  if (f.y_b.capacity()) _fpool.push_back(std::move(f.y_b));
}

// Antenna B's half of handle_watch_hdz: each block's bank of B through the delay and B's resampler, then the block to
// the front end's queue. A's resampler and this one are made for the same watch and see the same banks, so the two
// halves of a block come out the same length.
void Radio::resample_b_loop() {
  boost_thread("hdz antenna b");
  keep_off_slow_cores("hdz antenna b", _fast_cores);
  std::unique_ptr<hdz::Resampler> rs;
  hdz::AntennaPrep prep;
  uint64_t watch = 0;
  std::unique_lock<std::mutex> l(_bm);
  for (;;) {
    _bcv.wait(l, [&] { return !_bq.empty() || _b_quit; });
    if (_bq.empty()) return;
    FBlock blk = std::move(_bq.front());
    _bq.pop_front();
    l.unlock();
    _bcv.notify_all();  // room for the DSP thread
    const auto t0 = std::chrono::steady_clock::now();
    if (!rs || blk.watch != watch) {
      rs = std::make_unique<hdz::Resampler>(blk.shift);
      rs->remove_dc();
      prep = {};
      watch = blk.watch;
    }
    {
      std::lock_guard<std::mutex> f(_fqm);
      if (!_fpool.empty()) {
        blk.y_b = std::move(_fpool.back());
        _fpool.pop_back();
      }
    }
    const size_t pairs = blk.iq_b.size() / 2;
    prep.process(blk.iq_b.data(), pairs);
    blk.y_b.resize(pairs * hdz::Resampler::UP / hdz::Resampler::DOWN + 2);
    rs->process(blk.iq_b.data(), pairs, blk.y_b.data());
    blk.y_b.resize(blk.y.size());  // (the same count by construction; the front end reads this many of both)
    std::vector<int16_t> iq_b = std::move(blk.iq_b);
    queue_block(blk);
    const double s = since_s(t0);
    l.lock();
    _bpool.push_back(std::move(iq_b));
    _b_busy_s += s;
  }
}

// The level of the samples, a stretch at a time, and the gain that follows it (hdz_gain.h) while the Gain setting
// leaves it to the app. Two antennas share the gain: it follows the stronger, or that one would overload.
void Radio::hdz_gain_bank(double fs) {
  // every 16th sample (the chip's DC, ~2.4 of 2048, is far under HdzGain::kLow)
  for (size_t i = 0; i + 1 < _hiq.size(); i += 32) {
    const double a = _hiq[i] / 16.0, q = _hiq[i + 1] / 16.0;
    _lv_power += a * a + q * q;
  }
  if (_two || _best)
    for (size_t i = 0; i + 1 < _hiq_b.size(); i += 32) {
      const double a = _hiq_b[i] / 16.0, q = _hiq_b[i + 1] / 16.0;
      _lv_power_b += a * a + q * q;
    }
  _lv_samples += _hiq.size() / 2;
  if (_lv_samples < HdzGain::kStretchS * fs) return;
  const double n = static_cast<double>(_lv_samples) / 16;
  const double rms_a = std::sqrt(_lv_power / n), rms_b = std::sqrt(_lv_power_b / n), rms = std::max(rms_a, rms_b);
  _lv_power = _lv_power_b = 0;
  _lv_samples = 0;
  {
    std::lock_guard<std::mutex> l(_m);
    _level_rms = rms, _level_a = rms_a, _level_b = rms_b;
  }
  if (!_gain.automatic() || !_rx) return;
  const double before = _hgain.gain(), g = _hgain.update(rms);
  if (g == before) return;
  // the gain alone: the receiver writes it to the chip while the stream runs (patches/README.md)
  wsdr::RxSettings s = _rx->settings();
  if (s.agc) return;  // the chip's own gain control (KP_APP_GAIN=0)
  s.gain_db = g;
  _rx->set(s);
  KP_LOGI("radio: HDZero gain %.0f -> %.0f dB (level %.0f)", before, g, rms);
  std::lock_guard<std::mutex> l(_m);
  _hdz_gain_db = g;
}

void Radio::frontend_loop() {
  boost_thread("hdz front end");
  // One core faster than the rest (a phone's X925, the only one with room for the front end: dsp/hdz/README.md):
  // the front end stays on it. Cores alike (a Quest 3S): kept off the slow ones only. Pinned to one of four there,
  // the thread stood still for milliseconds whenever that core was given to something else.
  bool alone = false;
  const int fastest = fastest_core(&alone);
  int core = -2;  // where it is kept: -1 nowhere, -2 not decided yet
  std::shared_ptr<hdz::FrontEnd> fe;  // shared with the batches the equalizer thread still holds
  uint64_t watch = 0;
  double busy = 0;
  int64_t t0 = now_ms(), t_pin = t0;
  auto t_prev = std::chrono::steady_clock::now();
  bool deep = false;  // the queue is half full and that was logged
  while (!_stop) {
    FBlock blk;
    bool have = false;
    size_t depth = 0;
    {
      std::unique_lock<std::mutex> l(_fqm);
      _fqcv.wait_for(l, std::chrono::milliseconds(200), [&] { return !_fq.empty() || _stop; });
      if (!_fq.empty()) {
        blk = std::move(_fq.front());
        _fq.pop_front();
        have = true;
        depth = _fq.size();
      }
    }
    if (!have && fe) {  // 200 ms without samples: not watching (or the stream stalled): the old status goes
      fe.reset();
      _fe_locked = false, _fe_reading = 0;
      std::lock_guard<std::mutex> l(_m);
      _hstat = {};
    }
    if (have) {
      const auto ta = std::chrono::steady_clock::now();
      // A stall, for reading after a flight: a block 20 ms after the one before (they come every 0.2 ms), or the
      // queue half full.
      const double gap = std::chrono::duration<double>(ta - t_prev).count();
      const bool was_deep = deep;
      deep = depth >= (deep ? kFrontEndQueue / 8 : kFrontEndQueue / 2);
      if (fe && blk.watch == watch && (gap >= 0.020 || (deep && !was_deep)))
        KP_LOGW("stall: HDZero front end: %.1f ms since the block before, queue %zu of %zu, busy %.0f of the last %lld "
                "ms, dropped %llu", gap * 1e3, depth, kFrontEndQueue, busy * 1e3, (long long)(now_ms() - t0),
                (unsigned long long)_fdropped.load());
      t_prev = ta;
      if (!fe || blk.watch != watch) {
        fe = std::make_shared<hdz::FrontEnd>(blk.shift, kAvgCycles, blk.y_b.empty() ? 1 : 2);
        watch = blk.watch;
      }
      std::vector<hdz::EqIn> syms;
      {
        std::lock_guard<std::mutex> l(_eqm);
        if (!_epool.empty()) {
          syms = std::move(_epool.back());
          _epool.pop_back();
        }
      }
      syms.clear();
      fe->push_sync(blk.y.data(), blk.y.size(), syms, blk.y_b.empty() ? nullptr : blk.y_b.data());
      {  // for Best's selector on the DSP thread: is the antenna in use weak?
        const hdz::Status st = fe->status();
        _fe_locked = st.locked, _fe_reading = st.ant_snr_db[0];
      }
      busy += std::chrono::duration<double>(std::chrono::steady_clock::now() - ta).count();
      {
        std::lock_guard<std::mutex> l(_eqm);
        if (syms.empty()) {
          _epool.push_back(std::move(syms));
        } else {
          if (_eq.size() >= kEqQueue) {  // the equalizer is behind: drop the oldest batch, never wait
            _epool.push_back(std::move(_eq.front().syms));
            _eq.pop_front();
            _edropped++;
            _eq.front().gap = true;  // the batch after the drop
          }
          _eq.push_back(EBatch{fe, std::move(syms), false, blk.t_sampled});
        }
      }
      _eqcv.notify_one();
      std::lock_guard<std::mutex> l(_fqm);
      recycle(blk);
    }
    const int64_t t = now_ms();
    if (t - t_pin >= 100) {  // Android resets the affinity as often as every second (vivo X200 Pro): check often
      t_pin = t;
      const int mode = _pin, want = mode > 0 || (mode < 0 && alone) ? fastest : -1;
      if (want != core) {
        core = want;
        if (core < 0) {
          any_core();
          keep_off_slow_cores("hdz front end", _fast_cores);
        } else {
          KP_LOGI("radio: HDZero front end thread pinned to cpu%d: %s", core, keep_on_core(core) ? "ok" : "not pinned");
        }
      } else if (keep_on_core(core) && _repins++ == 0) {
        KP_LOGW("radio: HDZero front end thread moved off cpu%d by Android: put back (counted in the status)", core);
      }
    }
    if (t - t0 >= 1000) {
      std::lock_guard<std::mutex> l(_m);
      if (fe) _hstat = fe->status();
      _fload = busy / ((t - t0) / 1000.0);
      busy = 0;
      t0 = t;
    }
  }
}

void Radio::equalize_loop() {
  boost_thread("hdz equalizer");
  keep_off_slow_cores("hdz equalizer", _fast_cores);
  double busy = 0;
  uint64_t link_packets = 0;  // of the front end whose data link _osd holds
  const void *link_fe = nullptr;
  std::vector<std::vector<hdz::EqIn>> done;  // batches the front end's equalizer side gave back
  const hdz::FrontEnd::FrameFn on_cells = [this](const uint8_t *cells, size_t n) { this->on_cells(cells, n); };
  int64_t t0 = now_ms();
  while (!_stop) {
    EBatch b;
    {
      std::unique_lock<std::mutex> l(_eqm);
      _eqcv.wait_for(l, std::chrono::milliseconds(200), [&] { return !_eq.empty() || _stop; });
      if (!_eq.empty()) {
        b = std::move(_eq.front());
        _eq.pop_front();
      }
    }
    if (b.fe) {
      const auto ta = std::chrono::steady_clock::now();
      if (b.gap) b.fe->equalize_gap();  // symbols are missing: the frame in progress goes, the next start is awaited
      done.clear();
      _eq_t_sampled = b.t_sampled;
      b.fe->equalize(std::move(b.syms), on_cells, done);  // (it keeps the batch a few rounds: hdz::EqIn)
      if (const hdz::Osd &o = b.fe->osd(); o.packets != link_packets || b.fe.get() != link_fe) {
        std::lock_guard<std::mutex> l(_m);
        if (o.serial != _osd.serial || b.fe.get() != link_fe) _osd_gen++;
        _osd = o, link_packets = o.packets, link_fe = b.fe.get();
      }
      busy += std::chrono::duration<double>(std::chrono::steady_clock::now() - ta).count();
      b.fe.reset();
      std::lock_guard<std::mutex> l(_eqm);
      for (auto &v : done)
        if (_epool.size() < kEqQueue) _epool.push_back(std::move(v));
    }
    const int64_t t = now_ms();
    if (t - t0 >= 1000) {
      std::lock_guard<std::mutex> l(_m);
      _eload = busy / ((t - t0) / 1000.0);
      busy = 0;
      t0 = t;
    }
  }
}

// Equalizer thread: one frame's picture stream, to the decode thread.
void Radio::on_cells(const uint8_t *cells, size_t n) {
  std::vector<uint8_t> v;
  {
    std::lock_guard<std::mutex> l(_hdqm);
    if (!_hdpool.empty()) {
      v = std::move(_hdpool.back());
      _hdpool.pop_back();
    }
  }
  v.assign(cells, cells + n);
  {
    std::lock_guard<std::mutex> l(_hdqm);
    if (_hdq.size() >= kDecodeQueue) {  // the decoder is behind: drop the oldest frame, never wait
      _hdpool.push_back(std::move(_hdq.front().cells));
      _hdq.pop_front();
      _hddropped++;
    }
    _hdq.push_back(HFrame{std::move(v), _eq_t_sampled});
  }
  _hdqcv.notify_one();
}

void Radio::decode_hdz_loop() {
  boost_thread("hdz decode");
  keep_off_slow_cores("hdz decode", _fast_cores);
  std::vector<uint8_t> rgbx(size_t(hdz::W) * hdz::H * 4);
  // Two threads decode each frame: this one and a helper each take the next picture row not yet taken, so the split
  // follows whichever core is faster at the moment and a helper that wakes late costs nothing.
  std::mutex hm;
  std::condition_variable hcv;
  const std::vector<uint8_t> *job = nullptr;  // under hm: a frame the helper has not joined yet
  bool helping = false, quit = false;         // under hm
  std::atomic<int> next_row{0};
  const auto rows = [&](const std::vector<uint8_t> &cells) {
    for (int r; (r = next_row.fetch_add(1)) < hdz::ROWS;) hdz::decode_rows(cells.data(), cells.size(), rgbx.data(), r, r + 1);
  };
  std::thread helper([&] {
    boost_thread("hdz decode helper");
    keep_off_slow_cores("hdz decode helper", _fast_cores);
    std::unique_lock<std::mutex> l(hm);
    for (;;) {
      hcv.wait(l, [&] { return job || quit; });
      if (!job) return;
      const std::vector<uint8_t> *cells = job;
      job = nullptr, helping = true;
      l.unlock();
      rows(*cells);
      l.lock();
      helping = false;
      hcv.notify_all();
    }
  });
  const FrameSink sink = _gate.sink();
  hdz::Osd osd;
  double busy = 0;
  int64_t t0 = now_ms();
  uint64_t decoded = 0, decoded_at_last = 0;
  while (!_stop) {
    std::vector<uint8_t> cells;
    double t_sampled = 0;
    {
      std::unique_lock<std::mutex> l(_hdqm);
      _hdqcv.wait_for(l, std::chrono::milliseconds(200), [&] { return !_hdq.empty() || _stop; });
      if (!_hdq.empty()) {
        cells = std::move(_hdq.front().cells);
        t_sampled = _hdq.front().t_sampled;
        _hdq.pop_front();
      }
    }
    if (!cells.empty()) {
      const auto ta = std::chrono::steady_clock::now();
      next_row = 0;
      {
        std::lock_guard<std::mutex> l(hm);
        job = &cells;
      }
      hcv.notify_all();
      rows(cells);
      {
        std::unique_lock<std::mutex> l(hm);
        job = nullptr;  // if the helper never woke, this thread did every row
        hcv.wait(l, [&] { return !helping; });
      }
      if (_hdz_live) {  // (not a frame still on its way from a watch that has ended)
        if (_osd_shown && _osd_painter.has_font()) {  // the OSD into the picture, as the data link has it now
          {
            std::lock_guard<std::mutex> l(_m);
            osd = _osd;
          }
          _osd_painter.draw(osd, rgbx.data(), hdz::W, hdz::H);
        }
        Frame f{rgbx.data(), hdz::W, hdz::H, 0, hdz::H, {}};
        if (t_sampled > 0) f.times = {t_sampled - kLastLineAgoS - kPictureS, t_sampled - kLastLineAgoS};
        sink(f);
      }
      decoded++;
      _last_frame_ms = now_ms();
      busy += since_s(ta);
      std::lock_guard<std::mutex> l(_hdqm);
      if (_hdpool.size() < 2 * kDecodeQueue) _hdpool.push_back(std::move(cells));
    }
    const int64_t t = now_ms();
    if (t - t0 >= 1000) {
      std::lock_guard<std::mutex> l(_m);
      _hfps = static_cast<float>((decoded - decoded_at_last) * 1000.0 / (t - t0));
      decoded_at_last = decoded;
      _hdload = busy / ((t - t0) / 1000.0);
      busy = 0;
      t0 = t;
    }
  }
  {
    std::lock_guard<std::mutex> l(hm);
    quit = true;
  }
  hcv.notify_all();
  helper.join();
}

// The scan's try of an HDZero channel, on the capture of its step (the carrier at the channel, shift_hz from the
// hardware centre): a fresh front end over it. A pilot when it locks.
std::vector<Pilot> Radio::scan_hdz_step(const std::vector<cf> &x, const char *name, double hz, double shift_hz,
                                        float level_db) {
  std::vector<int16_t> iq(2 * x.size());
  for (size_t i = 0; i < x.size(); i++) {
    iq[2 * i] = static_cast<int16_t>(std::lround(x[i].real()) * 16);
    iq[2 * i + 1] = static_cast<int16_t>(std::lround(x[i].imag()) * 16);
  }
  hdz::FrontEnd fe(shift_hz);
  fe.push(iq.data(), x.size(), [](const uint8_t *, size_t) {});
  const hdz::Status st = fe.status();
  KP_LOGI("scan: HDZero %s %.0f MHz (carrier %+.2f MHz of the centre) -> %s evm %.1f dB", name, hz / 1e6, shift_hz / 1e6,
          st.locked ? "HDZERO" : "no lock", st.evm_db);
  if (!st.locked) return {};
  Pilot pl;
  pl.kind = Kind::Hdz;
  pl.mhz = hz / 1e6;
  pl.name = name;
  pl.std_name = "HDZero";
  pl.snr_db = level_db;
  pl.evm_db = static_cast<float>(st.evm_db);
  pl.seen_ms = now_ms();
  return {pl};
}

uint32_t Radio::osd(hdz::Osd &out) {
  std::lock_guard<std::mutex> l(_m);
  out = _osd;
  return _osd_gen;
}

// Under _m: what the status says of an HDZero watch, after the keys both systems have.
void Radio::status_hdz(std::ostream &o) {
  const auto num = [](double v) { return std::isfinite(v) ? v : 0.0; };
  const int act = _ant_active;
  float snr[2] = {_hstat.ant_snr_db[0], _hstat.ant_snr_db[1]};
  if (act >= 0 && _hstat.ants > 0) {
    // Best: the front end reads the antenna in use alone. The idle one's figure is an estimate: that reading moved by
    // the two levels' ratio (what the selector compares). None without a reading or a level.
    const double r = _hstat.ant_snr_db[0], lv[2] = {_level_a, _level_b};
    const double idle = r > 0 && lv[0] > 0 && lv[1] > 0 ? r + 20 * std::log10(lv[!act] / lv[act]) : 0;
    snr[act] = static_cast<float>(r), snr[!act] = static_cast<float>(idle);
  }
  o << ",\"hdz\":{\"locked\":" << (_hstat.locked ? "true" : "false") << ",\"carrier_hz\":" << num(_hstat.carrier_hz)
    << ",\"clock_ppm\":" << num(_hstat.clock_ppm) << ",\"evm_db\":" << num(_hstat.evm_db)
    << ",\"frames\":" << _hstat.frames << ",\"dropped\":" << _hstat.dropped << ",\"fps\":" << num(_hfps)
    << ",\"frame_age_ms\":" << (_last_frame_ms < 0 ? -1 : now_ms() - _last_frame_ms)
    << ",\"ant_snr_db\":[" << num(snr[0]) << "," << num(snr[1]) << "],\"antennas\":" << _hdz_ants.load()
    << ",\"active\":" << act << ",\"switches\":" << _sel_switches << ",\"level\":" << num(_level_rms)
    << ",\"level_a\":" << num(_level_a) << ",\"level_b\":" << num(_level_b) << ",\"gain_db\":" << num(_hdz_gain_db)
    << ",\"fe_load\":" << num(_fload) << ",\"eq_load\":" << num(_eload) << ",\"decode_load\":" << num(_hdload)
    << ",\"resample_b\":" << num(_load_b) << ",\"fe_dropped\":" << _fdropped.load()
    << ",\"eq_dropped\":" << _edropped.load() << ",\"decode_dropped\":" << _hddropped.load()
    << ",\"repins\":" << _repins.load() << "}";
  std::string fc;  // the flight controller's name as the VTX sends it ("BTFL"; ff ff ff ff without one): bytes off the air
  for (int i = 1; i < 5 && _osd.have_status; i++)
    if (_osd.status[i] > 0x20 && _osd.status[i] < 0x7f) fc += char(_osd.status[i]);
  o << ",\"link\":{\"packets\":" << _osd.packets << ",\"bad\":" << _osd.bad << ",\"fc\":\"" << fc
    << "\",\"cols\":" << _osd.cols << ",\"rows\":" << _osd.rows << "}";
}

// Under _m, every few seconds of an HDZero watch.
void Radio::log_status_hdz(const wsdr::RxStatus &rs) {
  KP_LOGI("status: HDZero %.1f MHz, antennas %d%s, gain %.0f dB level %.0f (a %.0f b %.0f), load resample %.0f%% b %.0f%% "
          "front end %.0f%% equalize %.0f%% decode %.0f%%, dropped usb %llu stream %llu front end %llu equalize %llu "
          "decode %llu, restarts %llu, re-pins %llu, %s carrier %.0f Hz clock %.1f ppm evm %.1f dB, frames %llu dropped "
          "%llu, fps %.0f, link packets %llu bad %llu",
          _watch_hz / 1e6, _hdz_ants.load(), _ant_active < 0 ? "" : _ant_active ? " (best: B)" : " (best: A)",
          _hdz_gain_db, _level_rms, _level_a, _level_b, _load * 100, _load_b * 100, _fload * 100, _eload * 100,
          _hdload * 100, (unsigned long long)_dropped.load(), (unsigned long long)rs.mid_drops,
          (unsigned long long)_fdropped.load(), (unsigned long long)_edropped.load(),
          (unsigned long long)_hddropped.load(), (unsigned long long)rs.restarts, (unsigned long long)_repins.load(),
          _hstat.locked ? "locked" : "searching", _hstat.carrier_hz, _hstat.clock_ppm, _hstat.evm_db,
          (unsigned long long)_hstat.frames, (unsigned long long)_hstat.dropped, _hfps,
          (unsigned long long)_osd.packets, (unsigned long long)_osd.bad);
}

// DSP thread, once a second: antenna B's thread's load, and Best's changes of antenna.
void Radio::tick_hdz(double dt) {
  double busy_b;
  {
    std::lock_guard<std::mutex> l(_bm);
    busy_b = _b_busy_s;
    _b_busy_s = 0;
  }
  std::lock_guard<std::mutex> l(_m);
  _load_b = busy_b / dt;
  _sel_switches = _sel.switches();
}

}  // namespace kp
