#include "mt7921_adapter.h"

#include <birriasdr.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include "log.h"
#include "mute_repair.h"
#include "stream88xx.h"
#include "thread_placement.h"

namespace kp {
namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

constexpr size_t kBank = wsdr::Stream8822b::kBankSamples;
constexpr milliseconds kSettleMs{8}, kGainMs{15};
constexpr double kGainStep = 6, kGainMax = 30;
constexpr int kLnaMax = 5, kLpf = 4;    // (the filter stage's gain hardly changes the level: 2 dB from 0 to 8)
constexpr int kMostFailures = 5;        // runs of the stream in a row that end by themselves, before giving up
constexpr uint32_t kRecoveries = 3;     // BirriaSDR's own restarts within a run
constexpr uint64_t kRestartBanks = 250; // a gap this long (50 ms at 40 MS/s) is a restart of the stream

std::string reason(int error) {
  switch (error) {
    case BIRRIASDR_ERROR_COLD_BOOT:
      return "the adapter still runs its Wi-Fi firmware: unplug it and plug it back in";
    case BIRRIASDR_ERROR_BUSY: return "the adapter is in use by the system's Wi-Fi driver or another program";
    case BIRRIASDR_ERROR_UNSUPPORTED: return "this adapter needs a USB 3 port and cable";
    default: return birriasdr_strerror(error);
  }
}

double centre_of(const wsdr::RxSettings &s) { return std::round((s.centre > 0 ? s.centre : s.freq) / 5e6) * 5e6; }

birriasdr_gain gain_codes(double db) {
  return {static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(db / kGainStep)), 0, kLnaMax)), kLpf, 0};
}

// How many of a gap's samples went, from when the samples came: the run's least delayed ones say when the rest were due
// (as wsdr::CaptureClock, with its allowance for the chip's crystal: 100 ppm).
class GapClock {
public:
  void restart() { _any = false; }
  void came(size_t n, double fs, Clock::time_point t) {
    const double due = at(t) - (_sent + n) / fs;
    _late = _any ? std::min(_late + n / fs * 1e-4, due) : due;
    _any = true;
    _sent += n;
  }
  // Samples missing before a block of n that came at t after a gap; they count as sent from here on.
  double missing(size_t n, double fs, Clock::time_point t) {
    if (!_any) return 0;
    const double lost = std::max(0.0, (at(t) - _late) * fs - _sent - n);
    _sent += lost;
    return lost;
  }

private:
  double at(Clock::time_point t) const { return std::chrono::duration<double>(t - _t0).count(); }
  Clock::time_point _t0 = Clock::now();
  bool _any = false;
  double _late = 0, _sent = 0;
};

class Mt7921Adapter : public Adapter {
public:
  ~Mt7921Adapter() override { close(); }
  Traits traits() const override {
    return {.scan_db = kGainMax, .limits_softly = false, .dc_repairable = false, .passband = Passband::Mt7921,
            .folds = true};
  }

  void open(const wsdr::RxSettings &s, int, const std::string &, int fd) override {
    close();
    const int rc = fd >= 0 ? birriasdr_open_fd(&_dev, fd) : birriasdr_open(&_dev, 0);
    if (rc < 0) {
      _dev = nullptr;
      throw std::runtime_error("MT7921AU: " + reason(rc));
    }
    std::lock_guard<std::mutex> l(_m);
    _set = normalized(s);
    _st = {};
    _st.state = wsdr::RxState::Starting;
  }

  void close() override {
    stop();
    if (_dev) birriasdr_close(std::exchange(_dev, nullptr));
    std::lock_guard<std::mutex> l(_m);
    _st.state = wsdr::RxState::Closed;
  }

  wsdr::RxCaps caps() const override {
    wsdr::RxCaps c;
    c.pid = 0x7961;
    c.superspeed = true;
    c.chip = "MT7921AU";
    c.min_rate_sel = 1;
    c.paths = 1;
    c.gain_max = kGainMax;
    c.gain_step = kGainStep;
    return c;
  }

  void start(wsdr::BankSink sink) override {
    if (!_dev || _active) return;
    stop();  // (a worker that gave up)
    _sink = std::move(sink);
    _active = true;
    {
      std::lock_guard<std::mutex> l(_m);
      _st.gave_up = wsdr::RxGaveUp::None;
    }
    _worker = std::thread([this] { stream(); });
    _tuner = std::thread([this] { tune(); });
  }

  void stop() override {
    {
      std::lock_guard<std::mutex> l(_m);
      _active = false;
    }
    _cv.notify_all();
    if (_tuner.joinable()) _tuner.join();
    if (_worker.joinable()) {
      while (_reading) {  // (refused while a read is only starting: asked again)
        birriasdr_cancel_async(_dev);
        std::this_thread::sleep_for(milliseconds(2));
      }
      _worker.join();
    }
  }

  void set(const wsdr::RxSettings &s) override {
    {
      std::lock_guard<std::mutex> l(_m);
      _set = normalized(s);
      _news = true;
    }
    _cv.notify_all();
  }

  wsdr::RxSettings settings() const override {
    std::lock_guard<std::mutex> l(_m);
    return _set;
  }

  wsdr::RxStatus status() const override {
    std::lock_guard<std::mutex> l(_m);
    wsdr::RxStatus s = _st;
    s.running = _active;
    return s;
  }

private:
  // What the chip has been given, and so what the samples are of.
  struct Tuned {
    double centre = 0, gain_db = -1;
    int rate_sel = 0;
  };

  static wsdr::RxSettings normalized(wsdr::RxSettings s) {
    s.rate_sel = std::clamp(s.rate_sel, 1, 3);
    s.gain_db = std::clamp(s.gain_db, 0.0, kGainMax);
    s.agc = false;
    return s;
  }

  // ---- the stream's thread
  void stream() {
    boost_thread("mt7921");  // (BirriaSDR's USB thread, begun from this one, is as high)
    int failures = 0;
    while (_active) {
      _reading = true;
      _banks_this_run = 0;
      int rc = prepare();
      if (rc >= 0 && _active) rc = birriasdr_read_async(_dev, &on_samples, this, 0, kBank);
      _reading = false;
      if (!_active) break;
      if (rc >= 0) continue;  // cancelled for another rate
      if (_banks_this_run > 5000) failures = 0;  // a second of it
      if (!failed(rc, ++failures)) break;
      std::this_thread::sleep_for(milliseconds(100));
    }
    std::lock_guard<std::mutex> l(_m);
    _active = false;
  }

  // The settings for a stream not yet begun.
  int prepare() {
    std::lock_guard<std::mutex> d(_dev_m);
    wsdr::RxSettings s;
    {
      std::lock_guard<std::mutex> l(_m);
      s = _set;
    }
    const birriasdr_gain g = gain_codes(s.gain_db);
    for (const int rc : {birriasdr_set_sample_rate(_dev, static_cast<uint32_t>(wsdr::Receiver::rate_of(s.rate_sel))),
                         birriasdr_set_center_freq(_dev, static_cast<uint64_t>(centre_of(s))),
                         birriasdr_set_tuner_gain_mode(_dev, 1), birriasdr_set_gain_codes(_dev, &g),
                         birriasdr_set_recovery(_dev, kRecoveries, &on_gap, this)})
      if (rc < 0) return rc;
    std::lock_guard<std::mutex> l(_m);
    _tuned = {centre_of(s), s.gain_db, s.rate_sel};
    _gain_from = {};
    new_run({});
    return 0;
  }

  // False: it is no use to go on.
  bool failed(int rc, int failures) {
    const std::string why = reason(rc);
    KP_LOGW("mt7921: the stream ended: %s (failure %d)", why.c_str(), failures);
    const bool lost = rc == BIRRIASDR_ERROR_NO_DEVICE;
    const bool last = lost || rc == BIRRIASDR_ERROR_COLD_BOOT || failures >= kMostFailures;
    std::lock_guard<std::mutex> l(_m);
    _st.error = _st.last_fault = why;
    _st.restarts++;
    _st.state = lost ? wsdr::RxState::Lost : wsdr::RxState::Error;
    if (last) _st.gave_up = lost ? wsdr::RxGaveUp::AdapterLost : wsdr::RxGaveUp::StreamFailing;
    return !last;
  }

  // Under _m: the samples from `from` on are a new run of the stream.
  void new_run(Clock::time_point from) {
    _run++;
    _from = from;
  }

  static void on_gap(const birriasdr_recovery_event *e, void *self) {
    auto &a = *static_cast<Mt7921Adapter *>(self);
    a._gap = true;
    a._filled = 0;  // the bank under way has a hole in it
    a._mutes.restart();
    std::lock_guard<std::mutex> l(a._m);
    a._st.last_fault = birriasdr_strerror(e->error);
  }

  static void on_samples(const int16_t *iq, uint32_t n, uint64_t, void *self) {
    static_cast<Mt7921Adapter *>(self)->samples(iq, n);
  }

  void samples(const int16_t *iq, size_t n) {
    const Clock::time_point t = Clock::now();
    {
      std::lock_guard<std::mutex> l(_m);
      if (_retuning || t < _from) {  // of the frequency before, or of none
        _filled = 0;
        _mutes.restart();
        return;
      }
      if (std::exchange(_meta.gen, _run) != _run) {
        _filled = 0;
        _seq = 0;
        _gap = false;
        _clock.restart();
        _mutes.restart();
        _st.state = wsdr::RxState::Streaming;
        _st.error.clear();
      }
      _meta.fs = wsdr::Receiver::rate_of(_tuned.rate_sel);
      _meta.centre_hz = _tuned.centre;
      _meta.shift_hz = _set.freq - _tuned.centre;
      _meta.gain_db = t < _gain_from ? -1 : _tuned.gain_db;
      _st.gen = _meta.gen;
      _st.fs = _meta.fs;
      _st.centre_hz = _meta.centre_hz;
      if (std::exchange(_gap, false)) {
        const auto lost = static_cast<uint64_t>(std::lround(_clock.missing(n, _meta.fs, t) / kBank));
        if (lost >= kRestartBanks) {  // BirriaSDR started the chip again
          _meta.gen = _st.gen = ++_run;
          _seq = 0;
          _clock.restart();
          _st.restarts++;
        } else {
          _lost += std::max<uint64_t>(lost, 1);
          _st.drops += std::max<uint64_t>(lost, 1);
        }
      }
    }
    _clock.came(n, _meta.fs, t);
    n = _mutes.push(iq, n, &iq);
    while (n > 0) {
      const size_t take = std::min(n, kBank - _filled);
      for (size_t i = 0; i < take; i++) _words[_filled + i] = word(iq[2 * i], iq[2 * i + 1]);
      _filled += take, iq += 2 * take, n -= take;
      if (_filled == kBank) deliver();
    }
  }

  // 14 bits to 12, rounded.
  static uint64_t word(int i, int q) {
    const auto bits = [](int v) { return static_cast<uint64_t>(std::min((v + 2) >> 2, 2047) & 0xFFF); };
    return bits(i) | bits(q) << 12;
  }

  void deliver() {
    _filled = 0;
    _meta.gap = static_cast<uint32_t>(_lost);
    _seq += std::exchange(_lost, 0);
    _meta.seq = _seq++;
    _meta.t_utc = wsdr::utc_now() - kBank / _meta.fs;
    _banks_this_run++;
    _sink(reinterpret_cast<const uint8_t *>(_words.data()), sizeof _words, _meta);
    std::lock_guard<std::mutex> l(_m);
    _st.banks++;
  }

  // ---- the tuner's thread: what set() asks for, written to the chip while the stream runs
  void tune() {
    std::unique_lock<std::mutex> l(_m);
    while (_active) {
      _cv.wait(l, [&] { return _news || !_active; });
      if (!_active) break;
      _news = false;
      const wsdr::RxSettings s = _set;
      const Tuned was = _tuned;
      l.unlock();
      const bool done = write(s, was);
      l.lock();
      if (done) continue;
      _news = true;  // the stream is only starting, or ending: again soon, with what is asked for by then
      _cv.wait_for(l, milliseconds(5), [&] { return !_active; });
    }
  }

  bool write(const wsdr::RxSettings &s, const Tuned &was) {
    if (s.rate_sel != was.rate_sel) {
      birriasdr_cancel_async(_dev);  // the stream's thread begins the next run with what is asked for by then
      return false;
    }
    std::lock_guard<std::mutex> d(_dev_m);
    const double centre = centre_of(s);
    if (centre != was.centre) {
      {
        std::lock_guard<std::mutex> l(_m);
        _retuning = true;
      }
      const int rc = birriasdr_set_center_freq(_dev, static_cast<uint64_t>(centre));
      std::lock_guard<std::mutex> l(_m);
      _retuning = false;
      new_run(Clock::now() + kSettleMs);
      if (rc < 0) return refused("tune", rc);
      _tuned.centre = centre;
    }
    if (s.gain_db != was.gain_db) {
      {
        std::lock_guard<std::mutex> l(_m);
        _gain_from = Clock::time_point::max();
      }
      const birriasdr_gain g = gain_codes(s.gain_db);
      const int rc = birriasdr_set_gain_codes(_dev, &g);
      std::lock_guard<std::mutex> l(_m);
      _gain_from = Clock::now() + kGainMs;
      if (rc < 0) return refused("gain", rc);
      _tuned.gain_db = s.gain_db;
    }
    return true;
  }

  // Under _m. A write the chip did not take. True: nor will it another time.
  bool refused(const char *what, int rc) {
    if (rc == BIRRIASDR_ERROR_BUSY) return false;
    KP_LOGW("mt7921: %s: %s", what, birriasdr_strerror(rc));
    _st.last_fault = std::string(what) + ": " + birriasdr_strerror(rc);
    return rc == BIRRIASDR_ERROR_UNSUPPORTED || rc == BIRRIASDR_ERROR_INVALID;
  }

  birriasdr_dev_t *_dev = nullptr;
  std::mutex _dev_m;  // BirriaSDR's setters, each called by one thread at a time; taken before _m
  std::thread _worker, _tuner;
  std::atomic<bool> _active{false}, _reading{false};
  wsdr::BankSink _sink;

  mutable std::mutex _m;  // down to the next blank line
  std::condition_variable _cv;
  wsdr::RxSettings _set;
  bool _news = false, _retuning = false;
  wsdr::RxStatus _st;
  Tuned _tuned;
  uint32_t _run = 0;
  Clock::time_point _from, _gain_from;  // the samples are of _run, and at _tuned's gain, from these on

  // the stream's thread's
  std::array<uint64_t, kBank> _words;
  size_t _filled = 0;
  wsdr::BankMeta _meta;
  uint64_t _seq = 0, _lost = 0, _banks_this_run = 0;
  bool _gap = false;
  GapClock _clock;
  MuteRepair _mutes;
};

// A usbfs fd reads as the device's descriptors, the device's own (18 bytes) first.
bool is_mt7921(int fd) {
  uint8_t d[18];
  if (pread(fd, d, sizeof d, 0) != static_cast<ssize_t>(sizeof d)) return false;
  return (d[8] | d[9] << 8) == 0x0e8d && (d[10] | d[11] << 8) == 0x7961;
}

bool on_the_bus() {
  birriasdr_device_info info;
  for (uint32_t i = 0; birriasdr_get_device_info(i, &info) >= 0; i++)
    if (info.capabilities & BIRRIASDR_CAP_RX) return true;
  return false;
}

}  // namespace

std::unique_ptr<Adapter> find_mt7921(int fd) {
  if (const char *e = std::getenv("KP_ADAPTER"); e && !std::strcmp(e, "realtek")) return nullptr;
  if (fd >= 0 ? !is_mt7921(fd) : !on_the_bus()) return nullptr;
  return std::make_unique<Mt7921Adapter>();
}

}  // namespace kp
