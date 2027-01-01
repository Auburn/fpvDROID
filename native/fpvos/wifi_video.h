// fpvOS video from the Wi-Fi adapter's own samples (ar8030/phy.h, ar8030/decode.h), on a thread of its own. The
// goggles' radio still runs the link; its video takes no part. A study: MCS 0, 3, 5, 6, 8 and 10 are read at
// 5 MHz, 6, 8 and 10 at 10 MHz (10 only decoded, not demodulated: it is 64-QAM), 6 and 8 at 20 MHz.
#pragma once
#include "trace.h"
#include "perf.h"
#include "stream_policy.h"
#if defined(__linux__)
#include <sched.h>
#endif
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <future>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "decode.h"
#include "phy.h"
#include "phy20.h"
#include "stream.h"
#include "thread_placement.h"
#include "channels.h"
#include "wide5.h"
#include "switching.h"

namespace app {

class WifiVideo {
public:
  using cf = std::complex<float>;
  static constexpr double kTuneHz = 5844e6;  // clear of the adapter's DC point (the signal is at 5839)
  static constexpr double kGainDb = 5;       // a goggle's-distance signal clips above this

  struct Status {
    bool maps = false;
    double bursts = 0;  // a second
    double read = 0;    // share of the blocks the air unit sent that arrived readable, 0..1 (video or not)
    int shift = 0;
    double mbits = 0;   // of video, a second
    int rate = -1;      // the MCS most of the last second's bursts came at; -1: none read
    uint64_t lost = 0;  // pictures damaged since the start
  };

  ~WifiVideo() { stop(); }

  std::function<std::string()> note;  // set before start(): the rest of each line of the log
  // set before start(): the blocks that are the air unit's telemetry (ar8030/osd.h), where there is no goggle for them
  std::function<void(const uint8_t *, size_t)> telemetry;
  // set before start(): the air unit is only sending again what it has sent (nothing new for a third of a second: it
  // waits to hear that it arrived). Said every 100 ms while it lasts.
  std::function<void()> stuck;
  // What has come in so far, by rate and width (safe from any thread).
  fpvos::LinkCounts counts() const {
    fpvos::LinkCounts c;
    for (int i = 0; i < fpvos::kSteps; i++) c.halves[i] = _halves[i], c.bad[i] = _bad_halves[i], c.turns[i] = _turns[i];
    c.wide = _wide_halves;
    c.wide40 = _wide40_halves;
    return c;
  }
  std::atomic<uint32_t> missed{0};  // bursts missed and blocks given up, in all

  // false: no layout file at maps_path. want_key: asks the air unit for a keyframe, for a start and after a loss. (Not
  // otherwise: a keyframe is many times a picture's size, and the video stands still while it comes.)
  // width: the link's, MHz. 10: with the adapter tuned past the signal. Samples at 20 MS/s for each.
  bool start(const std::string &maps_path, ar8030::VideoStream::Sink sink, std::function<void()> want_key,
             int width = 5) {
    stop();
    if (!_maps.load(maps_path)) return false;
    const bool wide = width == 10;
    _wide = wide, _forty = width == 40, _twenty = width == 20 || _forty;
    _heard20 = 0, _heard40 = 0;
    _quit = false;
    // (a line a second of what is read, to find out why a picture stops: wifi.log beside the layout, this run's alone)
    _log_path = maps_path;
    _log_path.replace(_log_path.rfind('.'), std::string::npos, ".log");
    _thread = std::thread([this, sink, want_key] {
      kp::boost_thread("fpvOS receive");
#if defined(__linux__)
      // (a test, FPVOS_RXCPUS="6,7": the cores the demodulating thread may run on)
      if (const char *e = std::getenv("FPVOS_RXCPUS")) {
        cpu_set_t set;
        CPU_ZERO(&set);
        for (const char *q = e; *q;) {
          char *end = nullptr;
          const long n = std::strtol(q, &end, 10);
          if (end == q) break;
          if (n >= 0 && n < CPU_SETSIZE) CPU_SET(static_cast<int>(n), &set);
          q = *end ? end + 1 : end;
        }
        std::fprintf(stderr, "fpvos: demodulating thread on cores %s: %s\n", e, sched_setaffinity(0, sizeof set, &set) == 0 ? "ok" : "refused");
      }
#endif
      run(sink, want_key);
    });
    return true;
  }
  void set_want_width(int mhz) { _want_wide = mhz; }
  bool twenty_heard() const {  // 20 MHz video within wide_heard_window_ms() (survives a 36 ms retime without resetting Phy20)
    const long long at = _heard20;
    return at && std::chrono::steady_clock::now().time_since_epoch() - std::chrono::steady_clock::duration(at) <
                     std::chrono::milliseconds(fpvos::wide_heard_window_ms());
  }
  bool forty_heard() const {  // 40 MHz video within wide_heard_window_ms()
    const long long at = _heard40;
    return at && std::chrono::steady_clock::now().time_since_epoch() - std::chrono::steady_clock::duration(at) <
                     std::chrono::milliseconds(fpvos::wide_heard_window_ms());
  }
  void stop() {
    if (!_thread.joinable()) return;
    {
      std::lock_guard<std::mutex> l(_m);
      _quit = true;
    }
    _cv.notify_all();
    _thread.join();
    _queue.clear();
    _status = {};
  }
  int fastest_mcs() const { return kRates[std::size(kRates) - 1]; }  // that is read
  // set before start(): the air unit's control message (air_state.h), from any block that has one
  std::function<void(const uint8_t *, size_t)> control;
  std::function<void(float)> heard;  // set before start(): each burst's level (ar8030::Phy::Burst::level)
  // From the radio's DSP thread. Recycles pre-allocated Chunk vectors to avoid multi-MB heap churn under _m.
  void samples(const cf *a, const cf *b, size_t n, double centre_hz, double rate = ar8030::Phy::kRate) {
    Chunk c;
    {
      std::lock_guard<std::mutex> l(_m);
      if (!_spare.empty()) c = std::move(_spare.back()), _spare.pop_back();
    }
    c.a.assign(a, a + n);
    c.b.assign(b, b + n);
    c.centre = centre_hz;
    c.rate = rate;
    {
      std::lock_guard<std::mutex> l(_m);
      if (_queue.size() >= 100) {
        if (_spare.size() < 8) _spare.push_back(std::move(_queue.front()));
        _queue.pop_front(), perf::g_drops++;  // behind: the oldest goes
      }
      _queue.push_back(std::move(c));
    }
    _cv.notify_one();
  }
  Status status() {
    std::lock_guard<std::mutex> l(_m);
    return _status;
  }

private:
  struct Chunk {
    std::vector<cf> a, b;
    double centre;
    double rate = ar8030::Phy::kRate;
  };

  // A block of the slowest rate read as a packet (wide5.h, MCS 0): an idle air unit's carry only its control message.
  // bits: as the video path has them, one a tone, its tones numbered one off the faster rates'.
  void read_slow(int half, const ar8030::Bits &bits) {
    static_assert(ar8030::kTones == 432);
    int8_t soft[12 * ar8030::kWideDataTones];
    for (int i = 0; i < 12 * ar8030::kWideDataTones; i++) {
      const int symbol = i / ar8030::kWideDataTones;
      const int wide = _slow.tones[size_t((half * 12 + symbol) * ar8030::kWideDataTones + i % ar8030::kWideDataTones)];
      const int carrier = (wide < 216 ? wide - 216 : wide - 215) - 1;  // (the video path's: one lower)
      const int tone = !carrier || carrier < -216 ? -1 : carrier < 0 ? carrier + 216 : carrier + 215;
      const int at = symbol * ar8030::kTones + tone;
      soft[i] = tone < 0 ? 0 : (bits[size_t(at >> 3)] >> (7 - (at & 7)) & 1) ? 64 : -64;
    }
    _slow.decode(half, soft, *_slow_packet);
    tell(*_slow_packet);
  }
  // ---- what has come in, for the choice of rate and width (switching.h) ----
  std::atomic<uint64_t> _halves[fpvos::kSteps]{}, _bad_halves[fpvos::kSteps]{}, _turns[fpvos::kSteps]{};
  std::atomic<uint64_t> _wide_halves{0}, _wide40_halves{0};
  int _came = 0;  // the step of the last half burst whose rate was told
  void count(int mcs, bool right, int turns, int width_mhz) {
    if (const int i = fpvos::step_of(mcs); i >= 0) _came = i;
    _halves[_came]++, _turns[_came] += uint64_t(turns);
    if (!right) _bad_halves[_came]++;
    if (right && width_mhz == 40) _wide40_halves++;
    else if (right && width_mhz == 20) _wide_halves++;
  }
  void tell(const ar8030::Wide5::Packet &p) {
    if (control && p.ok && p.control_size >= 32) control(p.data.data() + p.control_at, p.control_size);
  }
  const ar8030::Wide5 _slow{0};
  std::unique_ptr<ar8030::Wide5::Packet> _slow_packet = std::make_unique<ar8030::Wide5::Packet>();

  void run(const ar8030::VideoStream::Sink &sink, const std::function<void()> &want_key) {
    auto asked = std::chrono::steady_clock::now();
    bool lost = true;  // no keyframe yet, or something missing since the last one
    double last = -1;  // the burst before
    double last20 = -1, centre20 = 0, last40 = -1, centre40 = 0;
    // (the answer to a keyframe request upsets the stream itself for a moment, where there are no goggles: what is
    // lost just after a keyframe is not asked about, or each request would bring the next. A decoder that is stuck is
    // noticed where the pictures are shown.)
    std::chrono::steady_clock::time_point keyed{};
    const auto broke = [&] {
      if (std::chrono::steady_clock::now() - keyed >= std::chrono::seconds(1)) lost = true;
    };
    static const int kShifts[] = {0, -1, 1, -2, 2};  // whole subcarriers the oscillators may be apart
    std::unique_ptr<ar8030::Phy> phy;
    std::unique_ptr<ar8030::Phy20> phy20, phy40;
    std::vector<cf> dec_a, dec_b;  // 40 MS/s -> 20 MS/s decimated buffer for 5 MHz decoder
    Trace trace;  // (a study, off unless FPVOS_TRACE names a folder)
    std::chrono::steady_clock::time_point narrow_at{};  // the last narrow burst
    uint64_t wide20 = 0;                                // 20 MHz bursts this second (also counted as "other")
    const auto packet = std::make_unique<ar8030::Wide5::Packet>();
    size_t rate20 = 0;  // of _rates20: the one the last block was read at
    // 20 MHz bursts being decoded, each on a thread of its own, taken in their order: this thread must keep up with the
    // samples (it decoded them itself, fell behind, and the samples dropped for that made the picture flicker).
    struct Decoded {
      ar8030::Wide5::Packet half[2];
      int rate[2] = {-1, -1};  // of _rates20, -1: not read
    };
    struct Decoding {
      double time;
      float coherence, level;
      ar8030::Job<std::unique_ptr<Decoded>> done;
    };
    std::deque<Decoding> decoding, decoding40;
    double phy_centre = 0, rate20_hz = 0;
    int shift = 0, bad_windows = 0;
    bool had = false;  // (a block has been read at this shift)
    uint64_t bursts = 0, given = 0, tried = 0;
    uint64_t at_rate[std::size(kRates) + 1] = {}, unread = 0, usable = 0, gaps = 0, far_gone = 0, bytes = 0, keys = 0, second = 0;
    double doubt = 0;
    uint64_t samples = 0, flown = 0, odd = 0;  // (flown, odd: the receiver's counts at the line before)
    uint64_t damaged = 0, repeats = 0, mended = 0, wrong = 0;
    // (a study: bursts with samples lost in them, and whole ones, and how many of each had codewords the code gave up)
    uint64_t lostb = 0, lostb_bad = 0, wholeb = 0, wholeb_bad = 0;
    ar8030::VideoStream video(
        [&](const uint8_t *d, size_t n, bool key) {
          keys += key;
          trace.line("picture %zu %d", n, int(key));
          if (key) lost = false, keyed = std::chrono::steady_clock::now();
          sink(d, n, key);
        },
        [&] { damaged++, broke(), trace.line("damaged"); });
    if (const char *e = std::getenv("FPVOS_HOLD")) video.kHold = std::atoi(e);  // (a test: the pictures held after damage)
    video.hold = !_wide && !_twenty;  // (10 MHz has no keyframes to wait for: holding is only a second's freeze)
    // At 10 MHz no keyframe may come (an air unit sends them only when asked, and it has not been seen to there): with
    // one kept from before (keyframe.h265 beside the layouts, jni/fpvos.cpp), the decoder starts from that and the air
    // unit's refresh, a part of the picture at a time, mends the rest.
    if (_wide || _twenty) {
      const std::string kept = _log_path.substr(0, _log_path.find_last_of('/') + 1) + "keyframe.h265";
      if (std::FILE *k = std::fopen(kept.c_str(), "rb")) std::fclose(k), video.begin();
    }
    // The air unit sends a block again when it has not heard that it arrived, a few blocks later: the copy would land
    // in the middle of the stream.
    std::deque<std::vector<uint8_t>> recent;
    const auto again = [&](const uint8_t *d, size_t n) {
      for (const std::vector<uint8_t> &r : recent)
        if (r.size() == n && !std::memcmp(r.data(), d, n)) return true;
      recent.emplace_back(d, d + n);
      if (recent.size() > 64) recent.pop_front();
      return false;
    };
    // For video: a resent block need not match to the byte, as bits read wrong are not put right here. Two different
    // blocks of coded video differ nearly everywhere, so one that differs in a sixteenth of its bytes is the same one.
    const auto resent = [&](const uint8_t *d, size_t n) {
      for (const std::vector<uint8_t> &r : recent) {
        const size_t most = std::max(r.size(), n) / 16, both = std::min(r.size(), n);
        size_t differ = std::max(r.size(), n) - both;
        for (size_t i = 0; i < both && differ <= most; i++) differ += r[i] != d[i];
        if (differ <= most) return true;
      }
      recent.emplace_back(d, d + n);
      if (recent.size() > 64) recent.pop_front();
      return false;
    };
    int told_port = -1;    // the port telemetry last came on
    bool goes_on = false;  // the last block without video started with telemetry
    // A packet that is right to the byte says what is in it: telemetry (its two first bytes), video (its port).
    const auto take = [&](const ar8030::Wide5::Packet &p, std::chrono::steady_clock::time_point now, auto &fresh,
                          auto &told) {
      bool any = false;  // video
      for (int i = 0; i < p.count; i++) {
        const uint8_t *const data = p.data.data() + p.parts[size_t(i)].at;
        const size_t len = p.parts[size_t(i)].size;
        if (len > 1 && data[0] == 0xFE && data[1] == 0xA5) {
          told_port = p.parts[size_t(i)].port;
          if (telemetry && !again(data, len)) telemetry(data, len);
          continue;
        }
        // (a message longer than a packet goes on in the next one on its port, without the two first bytes)
        if (len && p.parts[size_t(i)].port == told_port && told_port != kVideoPort) {
          if (telemetry && !again(data, len)) telemetry(data, len);
          continue;
        }
        if (!len || p.parts[size_t(i)].port != kVideoPort) continue;
        any = true;
        if (again(data, len)) {
          repeats++;
          if (stuck && now - fresh >= std::chrono::milliseconds(300) && now - told >= std::chrono::milliseconds(100))
            told = now, stuck();
          continue;
        }
        fresh = now;
        given++;
        bytes += len;
        video.push(data, len);
      }
      return any;
    };
    std::FILE *log = std::fopen(_log_path.c_str(), "w");
    const std::unique_ptr<std::FILE, int (*)(std::FILE *)> closes(log, [](std::FILE *f) { return f ? std::fclose(f) : 0; });
    auto since = std::chrono::steady_clock::now();
    auto fresh = since, told = since;  // the last block that was new; the last time stuck() was called
    uint64_t unread20 = 0;
    uint64_t us_wait = 0, us_take = 0, us_feed = 0;  // (20 MHz: where this thread's time goes)
    const auto us = [](std::chrono::steady_clock::time_point t) {
      return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t).count());
    };
    for (;;) {
      Chunk c;
      struct Recycle {
        WifiVideo *self;
        Chunk *c;
        ~Recycle() {
          if (c->a.capacity() == 0) return;
          std::lock_guard<std::mutex> l(self->_m);
          if (self->_spare.size() < 8) self->_spare.push_back(std::move(*c));
        }
      } recycle{this, &c};
      {
        std::unique_lock<std::mutex> l(_m);
        _cv.wait_for(l, std::chrono::milliseconds(250), [&] { return _quit || !_queue.empty(); });
        if (_quit) return;
        if (!_queue.empty()) c = std::move(_queue.front()), _queue.pop_front();
      }
      const auto now = std::chrono::steady_clock::now();
      const double dt = std::chrono::duration<double>(now - since).count();
      if (dt >= 1) {
        if (log && us_feed)
          std::fprintf(log, "20 MHz bursts heard but not read %llu; time, ms: %llu of which waiting for the decoder %llu, take %llu\n",
                       (unsigned long long)(phy20 && phy20->unread() >= unread20 ? phy20->unread() - unread20 : 0), (unsigned long long)(us_feed / 1000),
                       (unsigned long long)(us_wait / 1000), (unsigned long long)(us_take / 1000));
        us_wait = us_take = us_feed = 0;
        unread20 = phy20 ? phy20->unread() : 0;
        std::lock_guard<std::mutex> l(_m);
        // (the air unit sends a burst every cycle, whether or not it has video for it)
        int rate = -1;
        uint64_t most = 0;
        for (size_t i = 0; i < std::size(kRates) + 1; i++)
          if (at_rate[i] > most) most = at_rate[i], rate = i ? kRates[i - 1] : 0;
        _status = {true, bursts / dt, std::min(1.0, (2.0 * bursts - far_gone) / (2 * dt / ar8030::Phy::kCycle)),
                   kShifts[shift], bytes * 8 / dt / 1e6, rate, _status.lost + damaged};
        if (log) {
          std::fprintf(log, "%llu s: %llu bursts (MCS 0: %llu, 3: %llu, 5: %llu, 6: %llu, 8: %llu, 10: %llu, other: %llu), %llu blocks given, %llu too far gone, %.0f tones in doubt "
                            "a block, %llu kB, %llu keyframes, %llu gaps, %.2f s of samples, %llu found where due, %llu odd lengths, shift %d, queue %zu, %llu repeats, %llu damaged, %llu bits corrected, %llu codewords beyond it, %llu records bad of %llu, bursts with lost samples %llu (%llu failed) whole %llu (%llu failed), 20 MHz bursts %llu%s%s",
                       (unsigned long long)++second, (unsigned long long)bursts, (unsigned long long)at_rate[0],
                       (unsigned long long)at_rate[1], (unsigned long long)at_rate[2], (unsigned long long)at_rate[3],
                       (unsigned long long)at_rate[4], (unsigned long long)at_rate[5],
                       (unsigned long long)unread,
                       (unsigned long long)given, (unsigned long long)far_gone, bursts ? doubt / (2 * bursts) : 0,
                       (unsigned long long)(bytes / 1000), (unsigned long long)keys, (unsigned long long)gaps, samples / ar8030::Phy::kRate,
                       (unsigned long long)(phy && phy->flown() >= flown ? phy->flown() - flown : 0),
                       (unsigned long long)(phy && phy->odd() >= odd ? phy->odd() - odd : 0), kShifts[shift], _queue.size(),
                       (unsigned long long)repeats, (unsigned long long)damaged, (unsigned long long)mended, (unsigned long long)wrong,
                       (unsigned long long)video.bad_records, (unsigned long long)video.records,
                       (unsigned long long)lostb, (unsigned long long)lostb_bad, (unsigned long long)wholeb, (unsigned long long)wholeb_bad,
                       (unsigned long long)wide20, note ? note().c_str() : "", "\n");
          std::fflush(log);
        }
        samples = 0, flown = phy ? phy->flown() : 0, odd = phy ? phy->odd() : 0;
        std::fill(std::begin(at_rate), std::end(at_rate), 0);
        wide20 = bursts = given = unread = gaps = far_gone = bytes = keys = damaged = repeats = mended = wrong = lostb = lostb_bad = wholeb = wholeb_bad = 0, doubt = 0, since = now;
      }
      if (c.a.empty()) continue;
      if (lost && now - asked >= std::chrono::seconds(1)) want_key(), asked = now;
      // 40 MHz path when capturing at 40 MS/s: run only when 40 MHz is active, or when both 5 MHz and 20 MHz have
      // stopped decoding valid bursts (50 ms when 40 MHz is requested, else 200 ms / 400 ms), avoiding double-demod.
      const bool rate40 = c.rate > 30e6;
      const int want_w = _want_wide.load(std::memory_order_relaxed);
      const auto narrow_silent_ms = want_w >= 20 ? std::chrono::milliseconds(50) : std::chrono::milliseconds(200);
      const long long h20 = _heard20.load();
      const bool twenty_fresh = h20 && (now.time_since_epoch() - std::chrono::steady_clock::duration(h20)) <
                                           std::chrono::milliseconds(want_w >= 40 ? 50 : fpvos::wide_heard_window_ms());
      if (_forty && rate40) {
        const bool look40 = forty_heard() || (!twenty_fresh && now - narrow_at > narrow_silent_ms);
        if (!look40) phy40.reset();
        else {
          if (!phy40 || c.centre != centre40)
            phy40 = std::make_unique<ar8030::Phy20>(c.centre, 40e6, 40), centre40 = c.centre, last40 = -1;
          if (forty_heard()) samples += c.a.size() / 2;
          perf::Scope demod_time(perf::kDemod);
          phy40->feed(c.a.data(), c.b.data(), c.a.size(), [&](const ar8030::Phy20::Burst &burst) {
            const bool active40 = forty_heard();
            if (active40) {
              bursts++;
              wide20++;
              if (heard) heard(burst.level);
              if (last40 >= 0 && burst.time - last40 > 1.5 * ar8030::Phy::kCycle) broke(), gaps++, missed++;
            }
            last40 = burst.time;
            decoding40.push_back({burst.time, burst.coherence, burst.level,
                                  ar8030::Pool::run([this, first = rate20, soft0 = burst.soft[0], soft1 = burst.soft[1]] {
                                    auto out = std::make_unique<Decoded>();
                                    for (int h = 0; h < 2; h++)
                                      for (size_t k = 0; k < std::size(_rates20) && out->rate[h] < 0; k++) {
                                        const size_t at = (first + k) % std::size(_rates20);
                                        _rates20[at].decode(h, (h ? soft1 : soft0).data(), out->half[h]);
                                        if (out->half[h].ok) out->rate[h] = int(at);
                                      }
                                    return out;
                                  })});
          });
          while (!decoding40.empty() && (decoding40.size() > 6 || decoding40.front().done.wait_for(std::chrono::seconds(0)) == std::future_status::ready)) {
            const std::unique_ptr<Decoded> got = decoding40.front().done.get();
            const bool active40 = forty_heard();
            for (int h = 0; h < 2; h++) {
              const bool read = got->rate[h] >= 0;
              if (read) rate20 = size_t(got->rate[h]);
              // Ignore failed probe bursts while on 5/20 MHz so they never poison Switching or trigger keyframe storms.
              if (fpvos::should_count_wide_burst(read, active40)) count(read ? _rates20[rate20].mcs : -1, read, got->half[h].turns, 40);
              if (!read) {
                if (active40) far_gone++, missed++, broke();
                continue;
              }
              if (!active40 && h == 0) bursts++, wide20++;
              if (take(got->half[h], now, fresh, told)) _heard40 = now.time_since_epoch().count();
            }
            decoding40.pop_front();
          }
          if (forty_heard()) {
            phy20.reset(), phy.reset(), last20 = -1, last = -1;
            continue;
          }
        }
      }
      // 20 MHz: Phy20 natively resamples both 20 MS/s and 40 MS/s. Run only when 20 MHz is active, or when 5 MHz has
      // stopped decoding valid bursts (50 ms when 20 MHz is requested, 200 ms otherwise). Running Phy20 and Phy together
      // on the same thread while 5 MHz is still active exceeds 100% of one core and stalls the receive queue.
      const bool look = _twenty && (twenty_heard() || now - narrow_at > narrow_silent_ms);
      if (_twenty && !look) phy20.reset();  // (it counts time in samples: a gap would upset it)
      if (look) {
        if (!phy20 || c.centre != centre20 || c.rate != rate20_hz)
          phy20 = std::make_unique<ar8030::Phy20>(c.centre, c.rate, 20), centre20 = c.centre, rate20_hz = c.rate, last20 = -1;
        if (twenty_heard()) samples += rate40 ? c.a.size() / 2 : c.a.size();
        trace.samples(c.a.data(), c.b.data(), c.a.size(), c.centre, twenty_heard());
        perf::Scope demod_time(perf::kDemod);
        const auto t_feed = std::chrono::steady_clock::now();
        phy20->feed(c.a.data(), c.b.data(), c.a.size(), [&](const ar8030::Phy20::Burst &burst) {
          const bool active20 = twenty_heard();
          if (active20) {
            bursts++;
            wide20++;
            if (heard) heard(burst.level);
            if (last20 >= 0 && burst.time - last20 > 1.5 * ar8030::Phy::kCycle) broke(), gaps++, missed++;
          }
          last20 = burst.time;
          decoding.push_back({burst.time, burst.coherence, burst.level,
                              ar8030::Pool::run([this, first = rate20, soft0 = burst.soft[0], soft1 = burst.soft[1]] {
                                auto out = std::make_unique<Decoded>();
                                for (int h = 0; h < 2; h++)
                                  for (size_t k = 0; k < std::size(_rates20) && out->rate[h] < 0; k++) {
                                    const size_t at = (first + k) % std::size(_rates20);
                                    _rates20[at].decode(h, (h ? soft1 : soft0).data(), out->half[h]);
                                    if (out->half[h].ok) out->rate[h] = int(at);
                                  }
                                return out;
                              })});
        });
        while (!decoding.empty() && (decoding.size() > 6 || decoding.front().done.wait_for(std::chrono::seconds(0)) == std::future_status::ready)) {
          auto t = std::chrono::steady_clock::now();
          const std::unique_ptr<Decoded> got = decoding.front().done.get();
          us_wait += us(t);
          t = std::chrono::steady_clock::now();
          const bool active20 = twenty_heard();
          for (int h = 0; h < 2; h++) {
            const bool read = got->rate[h] >= 0;
            if (read) rate20 = size_t(got->rate[h]);
            trace.line("half %.6f %d %d %d %.3f %.0f", decoding.front().time, h, int(read), read ? _rates20[rate20].mcs : -1,
                       double(decoding.front().coherence), double(decoding.front().level));
            // Ignore failed probe bursts while on 5 MHz so they never poison Switching or trigger keyframe storms.
            if (fpvos::should_count_wide_burst(read, active20)) count(read ? _rates20[rate20].mcs : -1, read, got->half[h].turns, 20);
            if (!read) {
              if (active20) far_gone++, missed++, broke();
              continue;
            }
            if (!active20 && h == 0) bursts++, wide20++;
            if (take(got->half[h], now, fresh, told)) _heard20 = now.time_since_epoch().count();
          }
          decoding.pop_front();
          us_take += us(t);
        }
        us_feed += us(t_feed);
        // none for 250 ms: the air unit may be narrow, and is read as that too (below), to hear it and ask it wider
        if (twenty_heard()) {
          phy.reset(), last = -1;  // (likewise)
          continue;
        }
      }
      // 5 MHz decoder expects 20 MS/s: 7-tap half-band FIR decimate 2:1 when captured at 40 MS/s
      // (flat across -8.4..-3.4 MHz and >30 dB alias rejection vs lossy 2-tap boxcar).
      const cf *sa = c.a.data(), *sb = c.b.data();
      size_t sn = c.a.size();
      if (rate40) {
        const size_t dn = sn / 2;
        dec_a.resize(dn);
        dec_b.resize(dn);
        const auto decimate = [&](const cf *src, cf *dst) {
          for (size_t i = 0; i < dn; i++) {
            const size_t k = 2 * i;
            if (k >= 3 && k + 3 < sn) {
              dst[i] = 0.5f * src[k] + 0.28125f * (src[k - 1] + src[k + 1]) - 0.03125f * (src[k - 3] + src[k + 3]);
            } else {
              dst[i] = 0.5f * (src[k] + src[k + 1]);
            }
          }
        };
        decimate(c.a.data(), dec_a.data());
        decimate(c.b.data(), dec_b.data());
        sa = dec_a.data(), sb = dec_b.data(), sn = dn;
      }
      if (!phy || c.centre != phy_centre) {  // (the first samples, or the adapter has changed channel)
        phy_centre = c.centre;
        std::vector<const ar8030::Wide5 *> wide;
        for (const ar8030::Wide5 &r : _rates) wide.push_back(&r);
        std::vector<const ar8030::Wide5 *> wide10;
        for (const ar8030::Wide5 &r : _rates10) wide10.push_back(&r);
        phy = _wide ? std::make_unique<ar8030::Phy>(c.centre, kShifts[shift], std::move(wide10))
                    : std::make_unique<ar8030::Phy>(_maps, c.centre, kShifts[shift], std::move(wide));
      }
      samples += sn;
      perf::Scope demod_time(perf::kDemod);
      phy->feed(sa, sb, sn, [&](const ar8030::Phy::Burst &burst) {
        bursts++, tried++;
        if (burst.coded && !burst.unread) {
          const bool bad = burst.broken[0] > 0 || burst.broken[1] > 0;
          if (burst.zeros > 0) lostb++, lostb_bad += bad;
          else wholeb++, wholeb_bad += bad;
        }
        if (heard) heard(burst.level);
        if (last >= 0 && burst.time - last > 1.5 * ar8030::Phy::kCycle) broke(), gaps++, missed++;
        last = burst.time;
        const int limit = 40;  // tones in doubt past which a block is given up
        if (burst.unread) unread++;
        else if (!burst.wide) at_rate[0]++;
        else
          for (size_t i = 0; i < std::size(kRates); i++) at_rate[i + 1] += burst.wide->mcs == kRates[i];
        for (int h = 0; h < 2; h++) {
          // (a block the code vouches for is good however much of it was in doubt)
          const bool right = burst.coded && !burst.broken[h] && (!burst.wide || burst.packet[h].ok);
          if (right || (!burst.wide && burst.bad[h] <= limit)) narrow_at = now;
          if (burst.coded) mended += burst.fixed[h], wrong += std::max(burst.broken[h], 0);
          usable += right || (!burst.wide && burst.bad[h] <= limit);
          doubt += burst.bad[h];
          count(burst.wide ? burst.wide->mcs : burst.unread ? -1 : 0, right || (!burst.wide && burst.bad[h] <= limit),
                burst.wide ? burst.packet[h].turns : 0, 5);
          if (!right && (burst.wide || burst.bad[h] > limit)) {  // too far gone
            far_gone++, missed++, broke();
            continue;
          }
          if (burst.wide) {
            tell(burst.packet[h]);
            take(burst.packet[h], now, fresh, told);
            continue;
          }
          ar8030::Payload p{};
          const size_t len = _maps.apply(h, burst.bits[h], p);
          const uint8_t *const data = p.data();
          if (!len) {
            read_slow(h, burst.bits[h]);
            // (and the block after one with telemetry: where a message longer than a block goes on)
            const bool starts = data[0] == 0xFE && data[1] == 0xA5;
            if (telemetry && (starts || goes_on) && !again(data, ar8030::kPayload)) telemetry(data, ar8030::kPayload);
            goes_on = starts;
            continue;
          }
          if (resent(data, len)) {
            repeats++;
            if (stuck && now - fresh >= std::chrono::milliseconds(300) && now - told >= std::chrono::milliseconds(100))
              told = now, stuck();
            continue;
          }
          fresh = now;
          given++;
          bytes += len;
          video.push(data, len);
        }
      });
      // Hardly a block usable: the oscillators are another subcarrier apart. (Not for a signal that is merely weak for
      // a moment: trying the others takes seconds, with no picture.)
      if (tried >= 400) {
        // (once read, three such windows before another is tried: with the offset followed, a bad one is far more
        // often the signal than the subcarrier, and trying the others is seconds without a picture)
        if (usable >= tried / 20) bad_windows = 0, had = true;
        else if (++bad_windows >= (had ? 3 : 1)) shift = (shift + 1) % 5, phy.reset(), last = -1, bad_windows = 0, had = false;
        tried = usable = 0;
      }
    }
  }

  ar8030::Layout _maps;
  bool _wide = false, _twenty = false, _forty = false;
  std::atomic<int> _want_wide{5};
  std::atomic<long long> _heard20{0}, _heard40{0};  // (steady_clock ticks) the last 20 / 40 MHz video block
  static constexpr int kRates[] = {3, 5, 6, 8, 10};  // the faster ones
  static constexpr int kVideoPort = 4;
  const ar8030::Wide5 _rates[std::size(kRates)] = {ar8030::Wide5(3), ar8030::Wide5(5), ar8030::Wide5(6), ar8030::Wide5(8), ar8030::Wide5(10)};
  const ar8030::Wide5 _rates10[2] = {ar8030::Wide5(6, 10), ar8030::Wide5(8, 10)};
  const ar8030::Wide5 _rates20[2] = {ar8030::Wide5(6, 20), ar8030::Wide5(8, 20)};
  std::mutex _m;
  std::condition_variable _cv;
  std::deque<Chunk> _queue;
  std::vector<Chunk> _spare;
  Status _status;
  std::string _log_path;
  bool _quit = false;
  std::thread _thread;
};

}  // namespace app
