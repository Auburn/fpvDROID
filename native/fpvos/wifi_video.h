// fpvOS video from the Wi-Fi adapter's own samples (ar8030/phy.h, ar8030/decode.h), on a thread of its own. The
// goggles' radio still runs the link; its video takes no part. A study: MCS 0, 3, 5 and 6 alone are read.
#pragma once
#include "perf.h"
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
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "decode.h"
#include "phy.h"
#include "stream.h"
#include "thread_placement.h"
#include "channels.h"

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
  std::atomic<uint32_t> missed{0};  // bursts missed and blocks given up, in all

  // false: no layout file at maps_path. want_key: asks the air unit for a keyframe, for a start and after a loss. (Not
  // otherwise: a keyframe is many times a picture's size, and the video stands still while it comes.)
  // wide: a 10 MHz link (wifi10.layout beside it), from 40 MS/s with the adapter tuned past the signal.
  bool start(const std::string &maps_path, ar8030::VideoStream::Sink sink, std::function<void()> want_key,
             bool wide = false) {
    stop();
    if (!_maps.load(maps_path)) return false;
    _wide = wide;
    if (wide && !_ten.load(std::string(maps_path).insert(maps_path.rfind('.'), "10"))) return false;
    // (errors corrected, where the code's map is beside the layout: wifi10.ldpc)
    const auto map = [&](const char *rate) { return maps_path.substr(0, maps_path.rfind('.')) + rate + ".ldpc"; };
    _coded = wide && _code.load(map("10"));
    _coded3 = !wide && _code3.load(map("3"));
    _coded6 = !wide && _code6.load(map("6"));
    // (the faster rates as well, where their layouts are beside the other: wifi3.layout, wifi6.layout)
    const auto beside = [&](const char *rate) { return std::string(maps_path).insert(maps_path.rfind('.'), rate); };
    for (size_t i = 0; i < std::size(kRates); i++) _rates[i].load(beside(std::to_string(kRates[i]).c_str()));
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
  int fastest_mcs() const {  // that is read (after start())
    for (size_t i = std::size(kRates); i-- > 0;)
      if (_rates[i].bits) return kRates[i];
    return 2;  // (no faster layout: the ceiling that leaves MCS 0)
  }
  std::function<void(float)> heard;  // set before start(): each burst's level (ar8030::Phy::Burst::level)
  // From the radio's DSP thread.
  void samples(const cf *a, const cf *b, size_t n, double centre_hz) {
    {
      std::lock_guard<std::mutex> l(_m);
      if (_queue.size() >= 100) _queue.pop_front(), perf::g_drops++;  // behind: the oldest goes
      _queue.push_back({std::vector<cf>(a, a + n), std::vector<cf>(b, b + n), centre_hz});
    }
    _cv.notify_all();
  }
  Status status() {
    std::lock_guard<std::mutex> l(_m);
    return _status;
  }

private:
  struct Chunk {
    std::vector<cf> a, b;
    double centre;
  };

  void run(const ar8030::VideoStream::Sink &sink, const std::function<void()> &want_key) {
    auto asked = std::chrono::steady_clock::now();
    bool lost = true;  // no keyframe yet, or something missing since the last one
    double last = -1;  // the burst before
    // (the answer to a keyframe request upsets the stream itself for a moment, where there are no goggles: what is
    // lost just after a keyframe is not asked about, or each request would bring the next. A decoder that is stuck is
    // noticed where the pictures are shown.)
    std::chrono::steady_clock::time_point keyed{};
    const auto broke = [&] {
      if (std::chrono::steady_clock::now() - keyed >= std::chrono::seconds(1)) lost = true;
    };
    static const int kShifts[] = {0, -1, 1, -2, 2};  // whole subcarriers the oscillators may be apart
    std::unique_ptr<ar8030::Phy> phy;
    double phy_centre = 0;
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
          if (key) lost = false, keyed = std::chrono::steady_clock::now();
          sink(d, n, key);
        },
        [&] { damaged++, broke(); });
    if (const char *e = std::getenv("FPVOS_HOLD")) video.kHold = std::atoi(e);  // (a test: the pictures held after damage)
    video.hold = !_wide;  // (10 MHz has no keyframes to wait for: holding is only a second's freeze)
    // At 10 MHz no keyframe may come (an air unit sends them only when asked, and it has not been seen to there): with
    // one kept from before (keyframe.h265 beside the layouts, jni/fpvos.cpp), the decoder starts from that and the air
    // unit's refresh, a part of the picture at a time, mends the rest.
    if (_wide) {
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
    std::FILE *log = std::fopen(_log_path.c_str(), "w");
    const std::unique_ptr<std::FILE, int (*)(std::FILE *)> closes(log, [](std::FILE *f) { return f ? std::fclose(f) : 0; });
    auto since = std::chrono::steady_clock::now();
    auto fresh = since, told = since;  // the last block that was new; the last time stuck() was called
    for (;;) {
      Chunk c;
      {
        std::unique_lock<std::mutex> l(_m);
        _cv.wait_for(l, std::chrono::milliseconds(250), [&] { return _quit || !_queue.empty(); });
        if (_quit) return;
        if (!_queue.empty()) c = std::move(_queue.front()), _queue.pop_front();
      }
      const auto now = std::chrono::steady_clock::now();
      const double dt = std::chrono::duration<double>(now - since).count();
      if (dt >= 1) {
        std::lock_guard<std::mutex> l(_m);
        // (the air unit sends a burst every cycle, whether or not it has video for it)
        int rate = -1;
        uint64_t most = 0;
        for (size_t i = 0; i < std::size(kRates) + 1; i++)
          if (at_rate[i] > most) most = at_rate[i], rate = i ? kRates[i - 1] : 0;
        _status = {true, bursts / dt, std::min(1.0, (2.0 * bursts - far_gone) / (2 * dt / ar8030::Phy::kCycle)),
                   kShifts[shift], bytes * 8 / dt / 1e6, rate, _status.lost + damaged};
        if (log) {
          std::fprintf(log, "%llu s: %llu bursts (MCS 0: %llu, 3: %llu, 5: %llu, 6: %llu, other: %llu), %llu blocks given, %llu too far gone, %.0f tones in doubt "
                            "a block, %llu kB, %llu keyframes, %llu gaps, %.2f s of samples, %llu found where due, %llu odd lengths, shift %d, queue %zu, %llu repeats, %llu damaged, %llu bits corrected, %llu codewords beyond it, %llu records bad of %llu, bursts with lost samples %llu (%llu failed) whole %llu (%llu failed)%s%s",
                       (unsigned long long)++second, (unsigned long long)bursts, (unsigned long long)at_rate[0],
                       (unsigned long long)at_rate[1], (unsigned long long)at_rate[2], (unsigned long long)at_rate[3],
                       (unsigned long long)unread,
                       (unsigned long long)given, (unsigned long long)far_gone, bursts ? doubt / (2 * bursts) : 0,
                       (unsigned long long)(bytes / 1000), (unsigned long long)keys, (unsigned long long)gaps, samples / ar8030::Phy::kRate,
                       (unsigned long long)(phy && phy->flown() >= flown ? phy->flown() - flown : 0),
                       (unsigned long long)(phy && phy->odd() >= odd ? phy->odd() - odd : 0), kShifts[shift], _queue.size(),
                       (unsigned long long)repeats, (unsigned long long)damaged, (unsigned long long)mended, (unsigned long long)wrong,
                       (unsigned long long)video.bad_records, (unsigned long long)video.records,
                       (unsigned long long)lostb, (unsigned long long)lostb_bad, (unsigned long long)wholeb, (unsigned long long)wholeb_bad,
                       note ? note().c_str() : "", "\n");
          std::fflush(log);
        }
        samples = 0, flown = phy ? phy->flown() : 0, odd = phy ? phy->odd() : 0;
        std::fill(std::begin(at_rate), std::end(at_rate), 0);
        bursts = given = unread = gaps = far_gone = bytes = keys = damaged = repeats = mended = wrong = lostb = lostb_bad = wholeb = wholeb_bad = 0, doubt = 0, since = now;
      }
      if (c.a.empty()) continue;
      if (lost && now - asked >= std::chrono::seconds(1)) want_key(), asked = now;
      if (!phy || c.centre != phy_centre) {  // (the first samples, or the adapter has changed channel)
        phy_centre = c.centre;
        std::vector<const ar8030::WideLayout *> wide;
        for (const ar8030::WideLayout &r : _rates)
          if (r.bits) wide.push_back(&r);
        phy = _wide ? std::make_unique<ar8030::Phy>(_ten, c.centre, kShifts[shift])
                    : std::make_unique<ar8030::Phy>(_maps, c.centre, kShifts[shift], std::move(wide));
        if (_wide && _coded) phy->use(&_code);
        if (_coded3) phy->use(&_code3, 3);
        if (_coded6) phy->use(&_code6, 6);
      }
      samples += c.a.size();
      perf::Scope demod_time(perf::kDemod);
      phy->feed(c.a.data(), c.b.data(), c.a.size(), [&](const ar8030::Phy::Burst &burst) {
        bursts++, tried++;
        if (burst.coded && !burst.unread) {
          const bool bad = burst.broken[0] > 0 || burst.broken[1] > 0;
          if (burst.zeros > 0) lostb++, lostb_bad += bad;
          else wholeb++, wholeb_bad += bad;
        }
        if (heard) heard(burst.level);
        if (last >= 0 && burst.time - last > 1.5 * ar8030::Phy::kCycle) broke(), gaps++, missed++;
        last = burst.time;
        const int limit = burst.ten ? 150 : 40;  // tones in doubt past which a block is given up
        if (burst.ten) at_rate[std::size(kRates)]++;
        else if (burst.unread) unread++;
        else if (!burst.wide) at_rate[0]++;
        else
          for (size_t i = 0; i < std::size(kRates); i++) at_rate[i + 1] += burst.wide->mcs == kRates[i];
        for (int h = 0; h < 2; h++) {
          // (a block the code vouches for is good however much of it was in doubt)
          const bool right = burst.coded && !burst.broken[h];
          if (burst.coded) mended += burst.fixed[h], wrong += std::max(burst.broken[h], 0);
          usable += right || burst.bad[h] <= limit;
          doubt += burst.bad[h];
          if (!right && burst.bad[h] > limit) {  // too far gone
            far_gone++, missed++, broke();
            continue;
          }
          ar8030::Payload p{};
          ar8030::WidePayload q{};
          ar8030::Payload10 t{};
          const size_t len = burst.ten    ? burst.ten->apply(h, burst.tbits[h], t)
                             : burst.wide ? burst.wide->apply(h, burst.wbits[h], q)
                                          : _maps.apply(h, burst.bits[h], p);
          const uint8_t *const data = burst.ten ? t.data() : burst.wide ? q.data() : p.data();
          if (!len) {
            const size_t n = burst.ten    ? size_t(ar8030::kPayload10)
                             : burst.wide ? size_t(burst.wide->bytes)
                                          : size_t(ar8030::kPayload);
            if (telemetry && data[0] == 0xFE && data[1] == 0xA5 && !again(data, n)) telemetry(data, n);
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
  ar8030::Layout10 _ten;
  ar8030::Code _code, _code3, _code6;  // 10 MHz, and 5 MHz at MCS 3 and 6
  bool _coded = false, _coded3 = false, _coded6 = false;
  bool _wide = false;
  static constexpr int kRates[] = {3, 5, 6};  // the faster ones: a layout file each
  ar8030::WideLayout _rates[std::size(kRates)];
  std::mutex _m;
  std::condition_variable _cv;
  std::deque<Chunk> _queue;
  Status _status;
  std::string _log_path;
  bool _quit = false;
  std::thread _thread;
};

}  // namespace app
