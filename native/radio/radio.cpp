#include "radio.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <sstream>
#include <stdexcept>

#include "log.h"
#include "receiver.h"
#include "spectrum.h"
#include "stream88xx.h"
#include "thread_placement.h"
#include "unfold.h"

namespace kp {

namespace {
constexpr double kCapture = 0.09;    // s of IQ per scan step (60 ms acquisition + ~300 lines)
constexpr double kPsdSpan = 0.012;   // s of it for the spectrum
constexpr double kBurstSpan = 0.006;  // ... in a USB 2 link's bursts, nine times as long in coming (30 of them, 52 ms)
constexpr int64_t kSnrEveryMs = 500;  // live SNR while watching (~2 % of a core at 20 MS/s)
// A stream test counts from this long after it is asked for: the banks before are the old tuning's, then the break of the
// retune, and a fresh stream's first ones, of which some hosts always lose a few.
constexpr int64_t kTestSettleMs = 500;
constexpr double kTestHz = 5769e6;    // where a stream test tunes with no channel watched before
constexpr double kSnrSpan = 8e6;      // +- span the BW20 RX filter passes flat (-3 dB at ~9.2 MHz)
// Off-centre tuning at 40 MS/s: how far beside the pilot the hardware centre goes (Radio::offset_centre). The
// video swings about +-2.5 MHz around its carrier; this keeps that clear of the DC point and inside the flat band.
constexpr double kOffsetAim40 = 6e6;
// The bulk-IN transfers a watch at 40 MS/s on USB 3 keeps posted, where wifi-sdr posts 256. On a phone the stream
// thread is kept from the processor many times a second, for milliseconds at a time, and meanwhile the adapter
// fills what is posted: 256 transfers hold 10.5 ms of a 40 MS/s stream, 768 hold 31.5. With nothing left to fill,
// the chip's packet engine wedges or the bank is late, and banks are lost (MEASURED 2026-12-08 on a Pixel 8 Pro, not
// throttled: 18 a minute with 768 against 183). What it costs: a bank that waited comes that much later, where
// before it did not come at all; and every start of the stream posts them all (29 ms against 10), which is why a
// scan's and a sweep's steps, each a new start, keep wifi-sdr's number. So does 20 MS/s, where 256 hold 21 ms and
// nothing was lost. What this was measured against on the phones is in patches/c2h-wedge.md ("The posted transfers
// of a 40 MS/s watch").
constexpr int kWatchDepth40 = 768;

// The bulk-IN transfers a stream keeps posted (wsdr::RxSettings::depth; 0: wifi-sdr's own number). deep: it is the
// stream of a watch at 40 MS/s on USB 3. The debug switch WSDR_URB_DEPTH (the "env" extra) says the number instead,
// for every stream (at most 1024).
int posted_transfers(bool deep) {
  if (const char *d = std::getenv("WSDR_URB_DEPTH")) return std::max(0, std::atoi(d));
  return deep ? kWatchDepth40 : 0;
}

// A step's samples as a spectrum (Psd::db(): fftshifted, kFs wide, dB).
std::vector<float> spectrum_db(const std::vector<cf> &x) {
  Psd psd(1024);
  psd.add(x.data(), x.size());
  return psd.db();
}

// The receiver's reason for stopping, as the fallback rules know it (they build without wifi-sdr).
FallbackPolicy::Stopped stopped_of(wsdr::RxGaveUp g) {
  switch (g) {
    case wsdr::RxGaveUp::Wedged: return FallbackPolicy::Stopped::Wedged;
    case wsdr::RxGaveUp::StreamFailing: return FallbackPolicy::Stopped::StreamFailing;
    case wsdr::RxGaveUp::None:
    case wsdr::RxGaveUp::AdapterLost:
    case wsdr::RxGaveUp::RetuneFailing:
    case wsdr::RxGaveUp::ReopenFailed: break;
  }
  return FallbackPolicy::Stopped::Other;
}
}  // namespace

Radio::Radio(FrameSink frames, PictureKeeper keep) : _gate(std::move(frames), std::move(keep)) {}

Radio::~Radio() { close(); }

bool Radio::is_open() const {
  std::lock_guard<std::mutex> l(_m);
  return _open;
}

bool Radio::superspeed() const {
  std::lock_guard<std::mutex> l(_m);
  return _superspeed;
}

bool Radio::dead() const {
  std::lock_guard<std::mutex> l(_m);
  return _dead;
}

void Radio::open(int fd) {
  close();
  auto log = std::make_shared<Logger>();
  auto rx = std::make_unique<wsdr::Receiver>(log);
  wsdr::RxSettings s;
  s.freq = 5769e6;
  s.rate_sel = 1;  // 40 MS/s
  s.wide = true;
  s.agc = false;  // never the chip's own gain control (gain_control.h)
  s.gain_db = GainControl::kScan;
  s.depth = posted_transfers(false);  // (no watch's stream yet)
  // USB 2: however slow the link measures. What is under 5 MS/s makes no picture (unfold.h), blocks lost on the way do.
  rx->need_continuous(Unfolder::kFs);
  KP_LOGI("radio: opening adapter (%s)", fd >= 0 ? "Android fd" : "bus scan");
  rx->open(wsdr::kPid8812bu, s, -1, {}, fd);
  const auto caps = rx->caps();
  KP_LOGI("radio: %s, USB %s, fastest continuous rate %.1f MS/s", caps.chip.c_str(), caps.superspeed ? "3" : "2",
          wsdr::Receiver::rate_of(caps.min_rate_sel) / 1e6);
  if (!caps.superspeed) {
    // 5 MS/s, the most that USB 2 carries in a row, through the 20 MHz filter: an analog signal's whole swing is in it,
    // folded (unfold.h). What is asked for faster, a scan's and a sweep's steps, comes in bursts.
    s.rate_sel = kFoldedSel;
    s.narrow = false;
    s.allow_gapped = true;
    rx->set(s);
  }
  {
    std::lock_guard<std::mutex> l(_m);
    _superspeed = caps.superspeed;
    _chip = caps.chip;
    _gain_max = caps.gain_max;
    _paths = caps.paths;
    _open = true;
    _mode = Mode::Idle;
    _mode_epoch++;
    _watch_lost = 0;
    _req_hz = s.freq;
    _req_rate = s.rate_sel;
    _fb.adapter_opened();
    _dead = false;
    _wedged = false;
  }
  _banks = 0;
  _dropped = 0;
  _cores_back = 0;
  _stream_account.restart();  // this open's stream thread is a new one
  _stop = false;
  {
    std::lock_guard<std::mutex> l(_rxm);
    _rx = std::move(rx);
  }
  _gate.reset();
  _faults_seen = 0;
  _started = false;
  _combiner.new_adapter();
  _dsp = std::thread([this] { dsp_loop(); });
  _rx->start([this](const uint8_t *b, size_t n, const wsdr::BankMeta &m) { on_bank(b, n, m); });
  _started = true;
}

void Radio::close() {
  _stop = true;
  _qcv.notify_all();
  if (_rx) _rx->stop();
  if (_dsp.joinable()) _dsp.join();
  _usb_core.stop();  // (the DSP thread starts it)
  end_watch();
  _rec.close();  // a recording cut short: what was taken stays (its own threads write it out), its .json saying so
  // out of status_json()'s sight first, then closed: closing can take a while, and a status poll (the app's
  // main thread) must not wait for it
  std::unique_ptr<wsdr::Receiver> rx;
  {
    std::lock_guard<std::mutex> l(_rxm);
    rx = std::move(_rx);
  }
  if (rx) {
    rx->close();
    rx.reset();
    KP_LOGI("radio: closed");
  }
  {
    std::lock_guard<std::mutex> l(_m);
    _open = false;
    _mode = Mode::Idle;
  }
  std::lock_guard<std::mutex> q(_qm);
  _q.clear();
}

// (BankHoles spells out where a bank's quarters lie: wifi-sdr's numbers)
static_assert(BankHoles::kBank == wsdr::Stream8822b::kBankSamples && 8 * BankHoles::kAt == wsdr::Stream8822b::kPrefix &&
              8 * BankHoles::kQuarter == wsdr::Stream8822b::kChunk);

// Receiver stream thread: copy only.
void Radio::on_bank(const uint8_t *b, size_t n, const wsdr::BankMeta &m) {
  const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
  // when its last sample was taken: now, less the adapter's own shipping time (the USB transfer is not counted)
  const double t_sampled = now - m.end_us * 1e-6;
  thread_local StreamThread self;  // at this thread's first bank (every open's receiver has a thread of its own)
  if (ThreadCost cost; self.tick(now, &cost)) _stream_account.note(cost, now, _banks.load());
  std::vector<uint8_t> v;
  {
    std::lock_guard<std::mutex> l(_qm);
    if (!_pool.empty()) {
      v = std::move(_pool.back());
      _pool.pop_back();
    }
  }
  v.assign(b, b + n);
  {
    std::lock_guard<std::mutex> l(_qm);
    if (_q.size() >= _qcap) {
      const uint32_t passed_over = _q.front().passed_over + 1;
      _pool.push_back(std::move(_q.front().data));
      _q.pop_front();
      _q.front().passed_over += passed_over;
      _dropped++;
    }
    _q.push_back(Bank{std::move(v), m.seq, m.gen, m.fs, m.centre_hz, m.shift_hz, t_sampled, m.gain_db, {m.holes}});
  }
  _banks++;
  _qcv.notify_one();
}

// The hardware centre on the 5 MHz grid (where the chip's 40 MHz channels put it). At 40 MS/s: the one whose
// distance from the pilot is nearest the aim, either side.
// At 20 MS/s: the one nearest the pilot, which is where the watch is without off-centre tuning. The stream ends
// 10 MHz from its centre (the chip's 20 MHz filter), and a signal ~18 MHz wide loses one side as it sits off the
// middle: up to 3 MHz out the picture is the centred one, at 4 MHz bright colours begin to fade, at 5 MHz they
// wash out (kp_gen's colour bars through kp_replay --as20, its model of that filter; the figures are in
// patches/rate-20-filter.md). The grid offers the pilot one centre at most 2.5 MHz away and
// the next one at least 2.5 MHz away on the other side, so the near one it is; a pilot 2 MHz off the grid has the
// DC point at the edge of its video's swing that way, one on the grid has to live with it in the middle.
double Radio::offset_centre(double hz, double fs) {
  const double c0 = std::round(hz / 5e6) * 5e6;
  if (fs < 40e6) return c0;
  double best = c0, err = 1e18;
  for (int k = -3; k <= 3; k++) {
    const double c = c0 + k * 5e6, e = std::fabs(std::fabs(hz - c) - kOffsetAim40);
    if (e < err) err = e, best = c;
  }
  return best;
}

bool Radio::set_offset_tuning(bool on) {
  std::lock_guard<std::mutex> l(_m);
  if (_offset == on) return false;
  _offset = on;
  return true;
}

void Radio::tune(double hz, int rate_sel, bool watching, Kind kind) {
  wsdr::RxSettings s = _rx->settings();
  s.freq = hz;
  {
    std::lock_guard<std::mutex> l(_m);
    // recomputed on every watching tune, so a 20 MS/s fallback gets the centre for its own rate. Not for HDZero: its
    // 23 MHz would reach past the stream's flat band
    s.centre = watching && kind == Kind::Analog && _offset ? offset_centre(hz, wsdr::Receiver::rate_of(rate_sel)) : 0;
    s.depth = posted_transfers(watching && rate_sel == 1 && _superspeed);
  }
  if (s.centre > 0)
    KP_LOGI("radio: hardware centre %.0f MHz (pilot %+.1f MHz beside it)", s.centre / 1e6, (hz - s.centre) / 1e6);
  s.rate_sel = rate_sel;
  s.wide = true;
  const GainControl::Setting gain = _gain.for_tune(watching);  // by hand, or the app's pick (gain_control.h)
  s.agc = gain.chip;
  s.gain_db = gain.db;
  _rx->set(s);
  std::lock_guard<std::mutex> l(_m);
  _req_hz = hz;
  _req_rate = rate_sel;
}

// The four mode calls do nothing on a radio that is not open, and that is decided under the lock open() and
// close() set _open under: a call that races a close cannot leave the closed radio in its mode.
void Radio::scan(double prefer_hz, Kind prefer_kind) {
  std::lock_guard<std::mutex> l(_m);
  if (!_open) return;
  _resume_hz = prefer_hz > 0 ? prefer_hz : _mode == Mode::Watch ? _watch_hz : 0;
  _resume_kind = prefer_hz > 0 ? prefer_kind : _watch_kind;
  _mode = Mode::Scan;
  _mode_epoch++;
  // the status says "scan" from here on: its progress with it, not what the scan before left (the DSP thread
  // sets both again when it takes the scan up, and moves the step on only for the scan it is working on)
  _step = 0;
  _plan_n = ScanPlan::plan().size();
}

void Radio::watch(double hz, Kind kind) {
  std::lock_guard<std::mutex> l(_m);
  if (_open) set_watch(hz, kind);
}

void Radio::set_watch(double hz, Kind kind) {
  _watch_hz = hz;
  _watch_kind = kind;
  // HDZero on a USB 2 link: idle, the channel kept (5 MS/s is no HDZero signal, and looking for analog in its place
  // would show a picture of what was not asked for)
  _mode = kind == Kind::Hdz && !_superspeed ? Mode::Idle : Mode::Watch;
  _mode_epoch++;
}

void Radio::stream_test(int rate_sel, double seconds) {
  wsdr::RxStatus rs;
  {
    std::lock_guard<std::mutex> l(_rxm);
    if (_rx) rs = _rx->status();
  }
  std::lock_guard<std::mutex> l(_m);
  if (!_open) return;
  _mode = Mode::Test;
  _mode_epoch++;
  _test_rate = rate_sel;
  _test.start(wsdr::Receiver::rate_of(rate_sel), seconds, test_counts(rs), now_ms());
  _test_result.clear();
}

void Radio::sweep(double lo_hz, double hi_hz) {
  std::lock_guard<std::mutex> l(_m);
  if (!_open) return;
  _sweep.start(lo_hz, hi_hz);
  _mode = Mode::Sweep;
  _mode_epoch++;
}

void Radio::idle() {
  std::lock_guard<std::mutex> l(_m);
  if (!_open) return;
  _mode = Mode::Idle;
  _mode_epoch++;
}

bool Radio::set_watch_rate(int rate_sel, bool may_fall_back) {
  std::lock_guard<std::mutex> l(_m);
  if (_watch_rate == rate_sel && _watch_may_fall_back == may_fall_back) return false;
  _watch_rate = rate_sel;
  _watch_may_fall_back = may_fall_back;
  _fb.watch_rate_set();
  return true;
}

void Radio::set_conceal(bool on) { _gate.set_enabled(on); }

void Radio::set_fast_cores(bool on) { _fast_cores = on; }

Radio::ComboStatus Radio::combine_status() {
  std::lock_guard<std::mutex> l(_m);
  return _comb_status;
}

// The debug recording's share of a watched bank: its words as they came in, both paths (recording.h: copied while a
// recording is under way, nothing done otherwise).
void Radio::record_bank(const Bank &b) {
  _rec.bank({b.fs, b.centre_hz, b.shift_hz, _gain.asked_db()}, static_cast<uint32_t>(b.seq), b.data.data(),
            b.data.size() / 8);
}

void Radio::dsp_loop() {
  boost_thread("dsp");
  CoreKeeper cores("dsp", _fast_cores);
  Bank b;
  _load_t0_ms = now_ms();
  while (!_stop) {
    bool none;
    {
      std::unique_lock<std::mutex> l(_qm);
      _qcv.wait_for(l, std::chrono::milliseconds(200), [&] { return !_q.empty() || _stop; });
      if (_stop) break;  // close(): stops the receiver too, which is not a death
      none = _q.empty();
      if (!none) {
        b = std::move(_q.front());
        _q.pop_front();
      }
    }
    if (none) {
      // Outside the queue's lock: _m is never taken while holding it. And only once open() has the receiver
      // started: this thread runs before that call, and a receiver not yet running is not one that stopped.
      if (_started && _rx) {
        const wsdr::RxStatus st = _rx->status();
        if (_stop) break;  // close() got in between: it stopped the receiver itself
        note_faults(st);
        if (!st.running) {
          const bool wedged = st.gave_up == wsdr::RxGaveUp::Wedged;
          KP_LOGE("radio: receiver stopped (%s): %s", wsdr::rx_gave_up_name(st.gave_up), st.error.c_str());
          // nothing restarts it from here: say so, so the app can reopen the adapter (at once, if it wedged)
          std::lock_guard<std::mutex> m(_m);
          _dead = true;
          _wedged = wedged;
          _fb.receiver_stopped(stopped_of(st.gave_up), _mode == Mode::Watch, wsdr::Receiver::rate_of(_req_rate));
          break;
        }
        Mode mode;
        {
          std::lock_guard<std::mutex> l(_m);
          mode = _mode;
          if (_mode_epoch == _epoch_seen || !leaves_the_rate()) continue;
          _epoch_seen = _mode_epoch;
        }
        enter(mode);
      }
      continue;
    }
    const auto t0 = std::chrono::steady_clock::now();
    Mode mode;
    Kind kind;
    uint64_t epoch;
    {
      std::lock_guard<std::mutex> l(_m);
      mode = _mode;
      kind = _watch_kind;
      epoch = _mode_epoch;
    }
    const bool fresh = epoch != _epoch_seen;
    _epoch_seen = epoch;
    if (fresh) enter(mode);
    switch (mode) {
    case Mode::Watch: kind == Kind::Hdz ? handle_watch_hdz(b) : handle_watch(b); break;
    case Mode::Scan: handle_scan(b); break;
    case Mode::Sweep: handle_sweep(b); break;
    case Mode::Test: handle_test(b); break;
    case Mode::Idle: break;
    }
    {
      std::lock_guard<std::mutex> l(_qm);
      if (_pool.size() < _qcap) _pool.push_back(std::move(b.data));
    }
    _busy_s += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    const int64_t t = now_ms();
    if (t - _load_t0_ms >= 1000) {
      // between two banks: has Android taken the thread's cores off it (a trip out of the app does)?
      if (cores.look()) _cores_back++;
      // the receiver's status once a second, and once for all of this: each read takes its lock
      const wsdr::RxStatus rs = _rx ? _rx->status() : wsdr::RxStatus{};
      if (_rx) note_faults(rs);
      std::lock_guard<std::mutex> l(_m);
      _load = _busy_s / ((t - _load_t0_ms) / 1000.0);
      _busy_s = 0;
      _load_t0_ms = t;
      if (++_status_ticks % 5 == 0) {
        if (_mode == Mode::Watch) log_watch(rs);
        if (_mode == Mode::Test) log_test(rs);
      }
    }
  }
}

// Under _m: the mode asked for goes to another sample rate than the stream's, or is a stream test. It is taken up without
// a bank to begin with, as every other mode is with the next one: open() starts the stream at 40 MS/s, and there are phones
// on which none comes at that rate. A watch at 20 MS/s would never begin there.
bool Radio::leaves_the_rate() const {
  if (_mode == Mode::Watch && _watch_kind == Kind::Analog) return watch_rate() != _req_rate;
  return _mode == Mode::Test;
}

// The rate asked for, or 20 MS/s after a fallback where the watch may fall back. All on a 40 MHz channel (wifi-sdr
// RxSettings::wide). On a USB 2 link the one rate that it carries.
int Radio::watch_rate() const {
  if (!_superspeed) return kFoldedSel;
  return _watch_may_fall_back ? _fb.rate_for(_watch_rate) : _watch_rate;
}

// A mode change, on the DSP thread: the radio set up for it (a new watch builds a new decoder).
void Radio::enter(Mode mode) {
  end_watch();
  _watch_order.reset();
  if (mode != Mode::Watch) _fb.watch_ended();
  switch (mode) {
  case Mode::Watch: begin_watch(); break;
  case Mode::Scan: begin_scan(); break;
  case Mode::Sweep: begin_sweep(); break;
  case Mode::Test: begin_test(); break;
  case Mode::Idle: break;
  }
}

// The four ways into a mode, with the first bank after the mode call, or without one (leaves_the_rate).

void Radio::begin_watch() {
  double hz;
  int rate;
  bool may_fall_back;
  Kind kind;
  {
    std::lock_guard<std::mutex> l(_m);
    hz = _watch_hz;
    kind = _watch_kind;
    may_fall_back = _watch_may_fall_back && _superspeed;
    rate = watch_rate();
    _snr_db = -1;
    _carrier_hz = 0;
  }
  if (kind == Kind::Hdz) return begin_watch_hdz(hz);
  KP_LOGI("radio: watch %.3f MHz at %.0f MS/s", hz / 1e6, wsdr::Receiver::rate_of(rate) / 1e6);
  begin_analog(hz, rate, may_fall_back);
}

// An analog watch's stream, or a stream test's.
void Radio::begin_analog(double hz, int rate, bool may_fall_back) {
  _fb.watch_started(now_ms(), may_fall_back);
  _port_resets_seen = _rx->status().port_resets;
  _gain.watch_started(hz);
  _snr_psd.reset();
  _snr_t_ms = 0;
  tune(hz, rate, true);
}

void Radio::begin_scan() {
  auto plan = _scan.start();
  _plan_n = plan.size();
  _step = 0;
  {
    std::lock_guard<std::mutex> l(_m);
    _pilots.begin_scan();  // the status lists this scan's pilots from here on
  }
  _tries.clear();
  _steps_before = 0;
  _candidates.clear();
  KP_LOGI("radio: scan, %zu steps%s", plan.size(), _superspeed ? "" : ", in bursts (USB 2)");
  start_steps(std::move(plan));
}

void Radio::begin_sweep() {
  double lo, hi;
  std::vector<double> plan;
  {
    std::lock_guard<std::mutex> l(_m);
    lo = _sweep.lo();
    hi = _sweep.hi();
    plan = _sweep.pass();
    _band.sweep_started(lo, hi, now_ms());
  }
  KP_LOGI("radio: sweep %.0f..%.0f MHz, %zu steps a pass", lo / 1e6, hi / 1e6, plan.size());
  start_steps(std::move(plan));
  _analysers.sweep_started();
}

void Radio::begin_test() {
  int rate;
  double hz;
  {
    std::lock_guard<std::mutex> l(_m);
    rate = _test_rate;
    hz = _watch_hz > 0 ? _watch_hz : kTestHz;
    _test.tuned();
  }
  _test_port_resets = _rx->status().port_resets;
  _test_from_ms = now_ms() + kTestSettleMs;
  KP_LOGI("radio: stream test at %.1f MS/s", wsdr::Receiver::rate_of(rate) / 1e6);
  _usb_core.start();  // (it says of the phone which core that is, for a test to tell)
  begin_analog(hz, rate, false);
}

void Radio::note_faults(const wsdr::RxStatus &st) {
  if (st.restarts == _faults_seen) return;
  _faults_seen = st.restarts;
  KP_LOGW("radio: stream fault %llu (%llu banks so far, %u repeated starts): %s",
          static_cast<unsigned long long>(st.restarts), static_cast<unsigned long long>(st.banks), st.start_retries,
          st.last_fault.c_str());
}

// A new carrier or rate: a new decoder. No weights or noise estimates from the last one either, and the paths'
// time offset is measured again (it is a number of samples, so it depends on the rate).
void Radio::new_analog_watch(const Bank &b) {
  end_watch();
  AnalogWatch::Setup setup{b.fs, b.shift_hz, {}, _fast_cores};
  _helps.fill(setup.opts);
  auto made = std::make_unique<AnalogWatch>(setup, _picture, _gate, _cores_back);
  _combiner.reset({b.fs, b.shift_hz});
  _repair.new_stream();
  std::lock_guard<std::mutex> l(_m);
  _analog = std::move(made);
}

// Out of the status's sight first (the threads take a moment to end), with what it lost kept for the status's count.
void Radio::end_watch() {
  std::unique_ptr<AnalogWatch> analog;
  std::unique_ptr<HdzWatch> hdz;
  std::lock_guard<std::mutex> l(_m);
  if (_analog) _watch_lost += _analog->lost();
  if (_hdz) _watch_lost += _hdz->lost();
  analog = std::move(_analog);
  hdz = std::move(_hdz);
}

// The stream restarted with the same settings: the decoder is kept, and re-phases onto the new stream within a
// few lines (HDZero's locks again within a frame). True: one restart too many for 40 MS/s (FallbackPolicy; never in
// an HDZero watch). One for a reset of the USB port is not held against the rate.
bool Radio::stream_restarted(const Bank &b, int64_t t_ms) {
  const wsdr::RxStatus st = _rx ? _rx->status() : wsdr::RxStatus{};
  const bool port_reset = st.port_resets != _port_resets_seen;
  KP_LOGW("radio: stream restarted (gen %u, %s%s), decoder keeps going", b.gen, st.last_fault.c_str(),
          port_reset ? "; the USB port was reset" : "");
  if (port_reset) {
    _port_resets_seen = st.port_resets;
    _fb.port_reset(t_ms);
  }
  return _fb.stream_restarted(t_ms, b.fs);
}

// The receiver's count of the blocks its stream gave up on, read every FallbackPolicy::kPollMs with the busier
// processing thread's load. True: too many lately for 40 MS/s (never in an HDZero watch: it does not fall back).
bool Radio::blocks_lost(const Bank &b, int64_t t_ms) {
  if (!_rx || !_fb.poll_due(t_ms)) return false;
  double load;
  {
    std::lock_guard<std::mutex> l(_m);
    // the DSP thread, or the watch's busiest thread after it
    load = std::max({_load, _hdz ? _hdz->load() : 0, _analog ? _analog->load() : 0});
  }
  return _fb.blocks_lost(t_ms, b.fs, _rx->status().drops, load);
}

// The watch does not hold up at 40 MS/s (FallbackPolicy has it at 20 MS/s from here on): the bank in hand is
// from the old stream, the next ones come at 20 MS/s to a new decoder.
void Radio::fall_back(double hz) {
  end_watch();
  _watch_order.reset();
  tune(hz, 2, true);  // as a watch: off-centre tuning picks the centre for 20 MS/s
}

// The app's pick for the watch has changed (GainControl): it goes to the receiver as the gain alone, which it writes
// to the chip while the stream runs (patches/README.md): nothing restarts and no samples are lost, at most the line
// the change falls in shows it. Returns the gain, dB.
double Radio::write_watch_gain() {
  wsdr::RxSettings s = _rx->settings();
  s.gain_db = _gain.for_tune(true).db;
  _rx->set(s);
  return s.gain_db;
}

// The live SNR's spectrum is being taken, or is due: the bank in hand goes into it (measure_snr). Never for a USB 2
// link's folded stream: it has no band beside the carrier to read the noise in.
bool Radio::snr_due(double fs, int64_t t_ms) const {
  return fs != Unfolder::kFs && (_snr_psd || t_ms - _snr_t_ms >= kSnrEveryMs);
}

void Radio::measure_snr(const std::vector<cf> &iq, double fs, double centre_hz, double shift_hz, int64_t t_ms) {
  if (!snr_due(fs, t_ms)) return;
  if (!_snr_psd) {
    _snr_psd = std::make_unique<Psd>(1024);
    _snr_have = 0;
    _snr_need = static_cast<size_t>(kPsdSpan * fs);
  }
  _snr_psd->add(iq.data(), iq.size());
  _snr_have += iq.size();
  if (_snr_have < _snr_need) return;
  // Around the carrier (at shift_hz: beside the centre with off-centre tuning), within the band the RX filter
  // passes: the BW40 DFIR's +-ScanPlan::kEdge at 40 MS/s, the BW20 set's +-kSnrSpan at 20 MS/s.
  // Its SNR, and where it is in the same span: the VTX's frequency (no carrier placed: none).
  const double span = std::min(kSnrSpan, 0.4 * fs);
  const double pass = fs >= 40e6 ? ScanPlan::kEdge : span;
  const CarrierReading c = read_carrier(_snr_psd->db(), fs, shift_hz, span, pass);
  _snr_psd.reset();
  _snr_t_ms = now_ms();
  std::lock_guard<std::mutex> l(_m);
  _snr_db = c.snr_db;
  _carrier_hz = c.centre_hz ? centre_hz + *c.centre_hz : 0;
}

// The steps of a scan or of a sweep's pass, from the first, each capture first just enough for the spectrum.
// (_superspeed: open()'s, from before this thread ran)
void Radio::start_steps(std::vector<double> plan) {
  start_steps(std::move(plan), 1, _superspeed ? kPsdSpan : kBurstSpan);
}

// Steps at any rate, each capture first `seconds` of the stream.
void Radio::start_steps(std::vector<double> plan, int rate_sel, double seconds) {
  _step_sel = rate_sel;
  _steps.start(std::move(plan), static_cast<size_t>(seconds * wsdr::Receiver::rate_of(rate_sel)),
               _superspeed ? Steps::kSettleBanks : Steps::kSettleSlow);
  tune(_steps.hz(), _step_sel);
}

// The step after this one, retuned to now (the chip settles while this one is analysed). False: the plan is done.
bool Radio::next_step() {
  if (!_steps.next()) return false;
  tune(_steps.hz(), _step_sel);
  return true;
}

// A bank for the step under way: only those of its own retune, at its rate. True once its capture is whole.
bool Radio::capture_step(const Bank &b) {
  // (a bank with holes is none of a capture's: its spectrum would read the zeros as a quiet band. Left out, it is a
  // bank lost to the step, which the next one's number shows: Steps::take)
  if (b.holes || !b.tuned_to(_steps.hz(), wsdr::Receiver::rate_of(_step_sel))) return false;
  std::vector<cf> &iq = _iq.as_floats(b.data.size() / 8);
  unpack(b, kPathA, iq);
  return _steps.take(iq, b.seq, b.gen, b.centre_hz);
}

void Radio::handle_scan(Bank &b) {
  if (!_tries.empty()) return handle_scan_try(b);  // its last part
  if (_steps.done() || !capture_step(b)) return;
  if (_steps.need() < static_cast<size_t>(kCapture * kFs)) {
    // spectrum first: a step with no candidate is done now; otherwise keep capturing for the sync check
    const std::vector<float> db = spectrum_db(_steps.iq());
    add_spectrum(db, _steps.centre_hz());
    StepSignals s = find_step_signals(db, kFs, ScanPlan::kEdge);
    add_extra_steps(_scan.step(_steps.centre_hz(), s.whole, s.cut));  // now, while the next retune is still to come
    _humps.clear();
    if (_superspeed) _humps = std::move(s.whole);
    else _candidates.add(_steps.centre_hz(), s.whole);  // (bursts have no lines to check: once the plan is done)
    if (!_humps.empty()) {
      _steps.want(static_cast<size_t>(kCapture * kFs));
      return;
    }
  }
  scan_step_done();
}

// A signal that the scan's steps have only seen cut by an edge of one gets a step of its own (scan.h), taken right
// after this one. The sweep needs none: it finds signals in the band picture, which joins its steps.
void Radio::add_extra_steps(const std::vector<ScanPlan::Extra> &extra) {
  for (const auto &e : extra)
    KP_LOGI("scan: %.1f MHz step: extra step at %.1f MHz, for a signal at %.1f..%.1f MHz (0: an end no step saw), "
            "%.1f dB", _steps.centre_hz() / 1e6, e.hz / 1e6, e.lo_hz / 1e6, e.hi_hz / 1e6, e.snr_db);
  _steps.insert(ScanPlan::hz_of(extra));
}

void Radio::handle_sweep(Bank &b) {
  if (!capture_step(b)) return;
  if (!next_step()) {
    // a pass done: the next one, on the other grid. Unless a mode call came meanwhile: the next bank takes it up,
    // and a new sweep starts from its own first pass.
    std::vector<double> plan;
    {
      std::lock_guard<std::mutex> l(_m);
      if (_mode_epoch == _epoch_seen) _sweep.pass_done();
      plan = _sweep.pass();
    }
    start_steps(std::move(plan));
  }
  // the step just taken, while the chip retunes: measured with no lock held (its 12 ms of IQ in a row, which a TDD
  // frame or a burst shows in), then into the band picture
  const StepFindings f = _analysers.step(_steps.iq(), kFs, _steps.centre_hz(), ScanPlan::kEdge, _superspeed);
  std::lock_guard<std::mutex> l(_m);
  _band.add(f, now_ms());
}

void Radio::add_spectrum(const std::vector<float> &db, double centre_hz) {
  const std::vector<float> sm = smooth_db(db, kFs / db.size());
  std::lock_guard<std::mutex> l(_m);
  _band.add_levels(sm, kFs, centre_hz, ScanPlan::kEdge, now_ms());
}

void Radio::scan_step_done() {
  const double centre = _steps.centre_hz();  // the samples are centred on the hardware centre, not the request
  next_step();
  const std::vector<cf> x = _humps.empty() ? std::vector<cf>() : _steps.iq();
  const auto humps = _humps;
  std::vector<Pilot> found;
  for (const auto &h : humps) {
    const auto vc = check_video(x.data(), x.size(), kFs, h.offset_hz);
    KP_LOGI("scan: %.1f MHz hump %+.2f MHz (%.1f MHz wide, %.1f dB) -> %s %s lock %.2f", centre / 1e6,
            h.offset_hz / 1e6, h.width_hz / 1e6, h.snr_db, vc.video ? "VIDEO" : "no video", vc.std_name, vc.lock);
    if (vc.video) found.push_back(pilot_of(centre + h.offset_hz, h, vc));
  }
  const bool done = _steps.done();
  if (!scan_progress(found) || !done) return;
  // the plan done: its last part, then the end
  const bool more = _superspeed ? start_tries(hdz_scan_tries(), 1, kHdzCapture)
                                : start_tries(folded_scan_tries(), kFoldedSel, kCapture);
  if (!more) finish_scan();
}

Pilot Radio::pilot_of(double hz, const Hump &h, const VideoCheck &vc) {
  Pilot pl;
  pl.mhz = hz / 1e6;
  const auto *ch = nearest_channel(pl.mhz);
  pl.name = ch ? ch->name : "";
  pl.std_name = vc.std_name;
  pl.snr_db = h.snr_db;
  pl.lock = vc.lock;
  pl.seen_ms = now_ms();
  return pl;
}

// A step's pilots into the list, and the scan's progress into the status. False: the scan is not the radio's mode any
// more.
bool Radio::scan_progress(const std::vector<Pilot> &found) {
  std::lock_guard<std::mutex> l(_m);
  // A mode call made since this bank's mode was read (from another thread, while this step was analysed)
  // has the last word: the status shows its progress (a scan called again starts at 0), and the end of
  // this scan does not put a watch of its own choosing over it. The next bank takes that call up.
  const bool current = _mode_epoch == _epoch_seen;
  if (current) {
    _step = _steps_before + _steps.at();
    _plan_n = _steps_before + _steps.size();  // with the extra steps given so far
  }
  // this step's pilots into the list, less any that is only a strong VTX's copy (pilots.h)
  for (const auto &c : _pilots.add(found, _resume_hz / 1e6))
    KP_LOGI("scan: %.1f MHz taken as a copy of %.1f MHz", c.mhz, c.of_mhz);
  return current;
}

// The scan's last part begins. False: nothing to try.
bool Radio::start_tries(std::vector<ScanTry> tries, int rate_sel, double seconds) {
  _tries = std::move(tries);
  if (_tries.empty()) return false;
  _steps_before = _steps.size();
  std::vector<double> plan;
  for (const ScanTry &t : _tries) plan.push_back(t.hz);
  start_steps(std::move(plan), rate_sel, seconds);
  scan_progress({});
  return true;
}

// A bank for the try under way: once its capture is whole, the next one's retune, and this one looked at.
void Radio::handle_scan_try(Bank &b) {
  if (_steps.done() || !capture_step(b)) return;
  const ScanTry &tried = _tries[_steps.at()];
  const double centre = _steps.centre_hz();
  const std::vector<cf> x = _steps.iq();
  next_step();  // the chip settles on the next one while this one is looked at
  std::vector<Pilot> found;
  if (const std::optional<Pilot> p = tried.look(x, centre)) found.push_back(*p);
  if (scan_progress(found) && _steps.done()) finish_scan();
}

// On a USB 2 link: the signals the plan saw whole, each looked at for its lines at 5 MS/s, folded.
std::vector<Radio::ScanTry> Radio::folded_scan_tries() {
  std::vector<ScanTry> out;
  for (const auto &c : _candidates.pick())
    out.push_back({c.hz, [c](const std::vector<cf> &x, double centre_hz) -> std::optional<Pilot> {
      const VideoCheck vc = check_video(x.data(), x.size(), Unfolder::kFs, c.hz - centre_hz);
      KP_LOGI("scan: %.1f MHz (%.1f MHz wide, %.1f dB), folded -> %s %s lock %.2f", c.hz / 1e6, c.hump.width_hz / 1e6,
              c.hump.snr_db, vc.video ? "VIDEO" : "no video", vc.std_name, vc.lock);
      if (!vc.video) return std::nullopt;
      return pilot_of(c.hz, c.hump, vc);
    }});
  KP_LOGI("scan: USB 2, %zu signal(s) to look at one by one", out.size());
  return out;
}

// After a scan: the pilot watched before, if this scan saw it, else the strongest it saw; nothing seen, the one asked
// for all the same; nothing asked for, idle. Not over a mode call made meanwhile.
void Radio::finish_scan() {
  std::lock_guard<std::mutex> l(_m);
  if (_mode_epoch != _epoch_seen) return;
  const WatchPick w = _pilots.watch_after_scan(_resume_hz / 1e6, _resume_kind);
  KP_LOGI("scan: done, %zu pilot(s), %zu extra step(s), %zu place(s) tried by themselves%s", _pilots.list().size(),
          _scan.given(), _tries.size(), w.mhz > 0 ? (w.kind == Kind::Hdz ? ", watching HDZero" : ", watching") : "");
  if (w.mhz > 0) return set_watch(w.mhz * 1e6, w.kind);
  _mode = Mode::Idle;
  _mode_epoch++;
}

// A stream test is an analog watch whose stream is counted: a phone's USB is no better than the clocks it gives its
// cores, and those follow the work. MEASURED on an LG G7 (2026-12-23), a minute at 20 MS/s: with the banks only counted
// the thread that collects them ran at 1.2 to 2.1 GHz, and the RX-DMA stall took 17 to 34 % of the banks in four tests
// of four; a watch, its thread at 2.2 to 2.6 GHz, lost none (patches/c2h-wedge.md).
void Radio::handle_test(Bank &b) {
  count_test(b);
  handle_watch(b);
}

void Radio::count_test(const Bank &b) {
  const int64_t t = now_ms();
  if (t < _test_from_ms) return;
  bool reset = false, over;
  if (b.gen != _test_gen) {
    _test_gen = b.gen;
    const uint64_t resets = _rx->status().port_resets;
    reset = resets != _test_port_resets;
    _test_port_resets = resets;
  }
  {
    std::lock_guard<std::mutex> l(_m);
    // (not over a mode call made since this bank's mode was read: as at the end of a scan)
    if (_mode_epoch != _epoch_seen || std::fabs(b.fs - _test.fs()) > 1) return;
    over = _test.bank(b.seq, b.gen, b.holes.quarters(), reset, t, b.passed_over);
  }
  if (!over) return;
  const wsdr::RxStatus rs = _rx->status();
  std::lock_guard<std::mutex> l(_m);
  if (_mode_epoch != _epoch_seen) return;
  _test_result = _test.json(test_counts(rs), t, usb_core(), true);
  KP_LOGI("test: result %s", _test_result.c_str());
  _mode = Mode::Idle;
  _mode_epoch++;
}

}  // namespace kp
