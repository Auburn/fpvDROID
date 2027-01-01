// SPDX-License-Identifier: GPL-2.0-only
// An fpvOS air unit with the Wi-Fi adapter alone, no goggles (Windows, RTL8812BU). Experimental.
//
// The adapter answers each of the air unit's bursts, as the goggles do, with an 802.11n frame whose waveform is the
// reply's signal, released by a program of ours that runs inside the adapter's firmware. The video is read from the
// adapter's own samples (wifi_video.h). The replies are built from nothing (own_id.h, waveform.h, narrow.h), for this
// receiver's own ID: nothing recorded is needed. They are built once for a channel and kept (made-* files).
//
// In the folder given: dispatch.bin and stream2nb.bin (fw/ar_txtest_dispatch.S, ar_txtest_stream.S,
// assembled) and wifi.layout. A reply's frame is made for how far its frequency is above the Wi-Fi channel's centre:
// 4 MHz (5839), 5 MHz (most others), 3 MHz (5878).
#pragma once
#include "perf.h"
#include "air_power.h"
#include "air_settings.h"
#include "air_state.h"
#include "bind_state.h"
#include "commands.h"
#include "move_follow.h"
#include "narrow.h"
#include "own_id.h"
#include "reply_make.h"
#include "stream_policy.h"
#include "video_modes.h"
#include <limits>
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <set>
#include <map>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "RadiotapBuilder.h"
#include "cpu88xx.h"
#include "wifi_video.h"
#include "hal8822b_fw.h"
#include "log.h"
#include "logger.h"
#include "osd.h"
#include "receiver.h"
#include "session.h"
#include "stream88xx.h"
#include "thread_placement.h"
#include "usbmode.h"
#include "width.h"

namespace app {
namespace solo {

constexpr int kChannel = 167;          // 5835 MHz: the uplink (5839.079) then sits clear of the frame's weak spots
// A 10 MHz link (a study): the adapter on 5845, so that its DC point is outside the air unit's signal. It captures at
// 20 MS/s like any other (40 is more than its link carries beside the program: 220 us for a 205 us bank), with the
// receive filter wide open, which the decoder takes as they come. Its replies are a join, then the two with which the
// goggles ask for 10 MHz (a message to the air unit's app, and its radio's own request), then plain replies, the last
// kWidePlain of which are looped. The air unit must be set up for this width (build/air10).
constexpr int kWideChannel = 169;
constexpr double kWideCentre = 5845e6;
constexpr size_t kWideAsk = 900, kWidePlain = 256, kWideAfter = 876, kWideAgain = 64;
// Widened, only MCS 6 is read here, and the air unit sits at whatever rate it was last asked for: now and then the
// slowest (mcs=-1 in its log, 817 kbps, and nothing here reads as video). Until there is a picture, six of the pairing's
// replies that ask for MCS 6 are played one after another, then kRateGap of the plain ones, round and round. MEASURED on
// a P1 Air stuck so: MCS 6 within 14 s of this; the request's three replies alone, between plain ones, never did it.
constexpr size_t kRateFrom = 848, kRateRun = 6, kRateGap = 58;
// Wi-Fi channels are 5 MHz apart: for a frequency, how far above the channel's centre it is put (3, 4 or 5 MHz), and
// that channel.
inline int offset_of(int mhz) { return mhz % 5 >= 3 ? mhz % 5 : 5 + mhz % 5; }
inline int wifi_channel(int mhz) { return (mhz - offset_of(mhz) - 5000) / 5; }
// (A test, off unless asked: FPVOS_CHADD=n moves the adapter n Wi-Fi channels, 5 MHz each, up from its usual one. The
// receiver follows; the replies do not, so with it only reception can be judged. For narrowband replies, which
// need the adapter near the air unit's band: docs/adapter-low-level.md.)
inline int channel_add() { const char *e = std::getenv("FPVOS_CHADD"); return e ? std::atoi(e) : 0; }
constexpr size_t kBody = 15374;        // a prepared 20 MHz frame's body
constexpr size_t kNarrowBody = 7704, kNarrowBody5 = 3869;  // ... a 10 and a 5 MHz one (narrow.h)
constexpr size_t kJoin = 37 + kp::reply::kPlainFrames;     // frames of a join
constexpr size_t kWideSet = kWideAsk + 2 + kWideAfter;     // ... of a 10 MHz link's replies
constexpr size_t kBindSet = 22;                            // ... of a pairing
// From the air unit's burst to the release: its reply starts 3298 us after; the frame begins 15 us before the reply's
// own first sample, behind 36 us of Wi-Fi preamble; and a release takes 16 us to reach the air.
constexpr double kReleaseUs = 3298 - 15 - 36 - 16;

inline void nap(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

// A register read, tried again where the chip refuses it. MEASURED (S25 Ultra, 2026-12-13): one read of REG 0x568
// failed with LIBUSB_ERROR_PIPE a minute into a run, and ended it: 6.6 s without a picture. The chip refuses such a
// transfer now and then and takes the same one a moment later (the stream's gain writes have always been tried again,
// Quest 3S). Only a read that fails five times in a row is an error.
template <class Regs>
inline uint32_t read_again(Regs &r, uint16_t a) {
  for (int tries = 1;; tries++) {
    try {
      return r.r32(a);
    } catch (const std::exception &e) {
      if (tries >= 5) throw;
      KP_LOGW("fpvos: register %04x not read (%s): again (%d)", unsigned(a), e.what(), tries);
      nap(2);
    }
  }
}

inline std::vector<uint8_t> load(const std::string &path, size_t most) {
  std::vector<uint8_t> v(most);
  FILE *f = std::fopen(path.c_str(), "rb");
  v.resize(f ? std::fread(v.data(), 1, most, f) : 0);
  if (f) std::fclose(f);
  return v;
}

// The firmware image as devourer will load it, patched in memory for as long as this lives: a jump from its idle loop
// into padding, where HOOK calls our program. The adapter's ordinary use wants it unpatched again.
class Hook {
public:
  ~Hook() { remove(); }
  bool apply(const std::vector<uint8_t> &code) {
    constexpr uint32_t kAt = 0xa0, kIdle = 0x320, kRoom = 224;
    if (code.empty() || code.size() > kRoom) return false;
    uint8_t *fw = const_cast<uint8_t *>(reinterpret_cast<const uint8_t *>(array_mp_8822b_fw_nic));
    const auto le32 = [&](size_t at) { return uint32_t(fw[at] | fw[at + 1] << 8 | fw[at + 2] << 16 | fw[at + 3] << 24); };
    const size_t imem = 64 + le32(0x24) + 8, size = le32(0x30), n = (code.size() + 1) & ~size_t(1);
    // (the image is read-only data of this library: its pages are made writable, and left so)
    const uintptr_t page = uintptr_t(sysconf(_SC_PAGESIZE)), from = uintptr_t(fw) & ~(page - 1);
    if (mprotect(reinterpret_cast<void *>(from), uintptr_t(fw) + imem + size + 8 - from, PROT_READ | PROT_WRITE)) return false;
    uint8_t *p = fw + imem;
    if (p[kIdle] != 0xff || p[kIdle + 1] != 0x17) return false;  // (another build of the firmware)
    for (size_t i = 0; i < n; i += 2)  // the padding really is padding: nops and zeros
      if (!((p[kAt + i] == 0 && p[kAt + i + 1] == 0x65) || (p[kAt + i] == 0 && p[kAt + i + 1] == 0))) return false;
    _at = p, _was.assign(p, p + size + 8);
    const auto put = [&](size_t at, uint16_t v) {  // (a section's trailer makes its 16-bit XOR come to zero)
      p[size] ^= uint8_t(p[at] ^ v), p[size + 1] ^= uint8_t(p[at + 1] ^ (v >> 8));
      p[at] = uint8_t(v), p[at + 1] = uint8_t(v >> 8);
    };
    for (size_t i = 0; i < n; i += 2)
      put(kAt + i, uint16_t(code[i] | (i + 1 < code.size() ? code[i + 1] << 8 : 0)));
    put(kIdle, uint16_t(0x1000 | (((int(kAt) - int(kIdle + 2)) / 2) & 0x7ff)));  // b kAt
    put(0x318, 0x6500), put(0x31a, 0x6500);  // the call that starts the vendor's tasks (never returns): two nops
    return true;
  }
  void remove() {
    if (_at) std::memcpy(_at, _was.data(), _was.size()), _at = nullptr;
  }

private:
  uint8_t *_at = nullptr;
  std::vector<uint8_t> _was;
};

// Transmit memory and the capture's sample ring are one 256 KiB buffer (the ring its upper half). Frames may use any of
// its 128-byte pages, so link the free pages again over the lower half only. The boundary registers stay at that: put
// back to the driver's value, transmission broke where the pages first came round (the tenth frame).
constexpr int kPublicPages = 1024 - 3 * 64 - 1;
// The program takes its timing from a MAC register the host writes (0x708). On a phone that register has been read
// holding numbers nobody wrote there, and the program took them: its replies went out every 5.8 ms for 5.6 and across
// the air unit's bursts. The two instructions that store what it reads (a step of the next release, the period's new
// fraction) are made into nothing: it keeps to the plan it was started with. False: they were not found.
inline bool keep_to_the_plan(std::vector<uint8_t> &prog) {
  const std::vector<uint8_t> stores[2] = {{0x8d, 0xe3, 0x1f, 0xf7, 0x70, 0xd8},               // addu; sw v1, next
                                          {0x00, 0xf4, 0x42, 0x32, 0x3f, 0xf7, 0x44, 0xd8}};  // srl; sw v0, fraction
  size_t at[2];
  for (int i = 0; i < 2; i++) {
    const auto it = std::search(prog.begin(), prog.end(), stores[i].begin(), stores[i].end());
    if (it == prog.end()) return false;
    at[i] = size_t(it - prog.begin()) + stores[i].size() - 4;  // (the store: an extended instruction, 4 bytes)
  }
  for (size_t a : at) prog[a] = prog[a + 2] = 0x00, prog[a + 1] = prog[a + 3] = 0x65;  // nop, nop
  return true;
}

inline bool frames_in_lower_half(wsdr::Reg &r) {
  constexpr uint16_t kPages = 1024, kPublic = kPublicPages;
  for (uint16_t at : {0x0204, 0x0206, 0x0424, 0x0456}) r.w16(at, kPages);
  r.w16(0x0240, kPublic);
  r.w32(0x022C, r.r32(0x022C) | 1u << 31);
  r.w8(0x0208, uint8_t(r.r8(0x0208) | 1));  // link them
  bool done = false;
  for (int i = 0; i < 100 && !done; i++) done = !(r.r8(0x0208) & 1);
  return done;
}

// The air unit's rhythm in a recording: its bursts are 2.8 ms long, one every 5633.9 us.
struct Rhythm {
  double at = 0, period = 0, worst = 0;  // us from the arm to a burst's start, the cycle, the largest misfit
  int found = 0;
  float level = 0;  // the bursts' mean power
};
constexpr size_t kBlock = 32;                    // samples: 1.6 us
constexpr size_t kPerBank = 8192 / kBlock;       // 256
// One bank's power, 1.6 us at a time (the mean taken out), from its I and Q.
inline void powers(const int16_t *iq, float *out) {
  for (size_t b = 0; b < kPerBank; b++) {
    const int16_t *s = iq + 2 * b * kBlock;
    int32_t mi = 0, mq = 0;
    for (size_t i = 0; i < kBlock; i++) mi += s[2 * i], mq += s[2 * i + 1];
    const float fi = float(mi) / kBlock, fq = float(mq) / kBlock;
    float e = 0;
    for (size_t i = 0; i < kBlock; i++) e += (s[2 * i] - fi) * (s[2 * i] - fi) + (s[2 * i + 1] - fq) * (s[2 * i + 1] - fq);
    out[b] = e / kBlock;
  }
}
// p: kPerBank values for each of the banks in seqs, in order. bank_us: duration of one bank (409.6 at 20 MS/s, 204.8 at 40 MS/s).
inline Rhythm rhythm(const std::vector<float> &p, const std::vector<uint32_t> &seqs, double bank_us = 409.6) {
  const size_t blocks = p.size();
  const double block_us = bank_us / double(kPerBank);
  Rhythm out;
  if (blocks < 5000) return out;
  std::vector<float> q(blocks, 0.f);
  for (size_t b = 2; b + 2 < blocks; b++) q[b] = (p[b - 2] + p[b - 1] + p[b] + p[b + 1] + p[b + 2]) / 5;
  std::vector<float> sorted = q;
  const size_t p5 = blocks / 20, p99 = blocks * 99 / 100;
  std::nth_element(sorted.begin(), sorted.begin() + p5, sorted.end());
  const float low_p = sorted[p5];
  std::nth_element(sorted.begin() + p5 + 1, sorted.begin() + p99, sorted.end());
  const float level = std::max(30 * low_p, sorted[p99] / 30);
  const auto time_of = [&](size_t b) { return seqs[b / kPerBank] * bank_us + (b % kPerBank) * block_us; };
  std::vector<double> t;
  double power = 0;
  const size_t min_len = size_t((bank_us < 300.0 ? 1200.0 : 2600.0) / block_us), max_len = size_t(3000.0 / block_us);
  for (size_t b = 0, from = 0; b < blocks; b++) {
    const bool on = q[b] > level, was = b && q[b - 1] > level;
    if (on && !was) from = b;
    if (!on && was && b - from > min_len && b - from < max_len) {  // 2.6 to 3 ms
      // Skip bursts whose rising edge lands right after a dropped-bank gap: their true start was inside the gap.
      const size_t bi = from / kPerBank;
      const bool after_gap = (from % kPerBank) <= 4 && bi > 0 && seqs[bi] != seqs[bi - 1] + 1;
      if (!after_gap) {
        t.push_back(time_of(from));
        double sum = 0;
        for (size_t i = from; i < b; i++) sum += q[i];
        power += sum / double(b - from);
      }
    }
  }
  const float strength = t.empty() ? 0.f : float(power / double(t.size()));
  double period = 5633.9;
  double at = 0;
  if (!t.empty()) {
    // Robust initial phase: median remainder mod 5633.9 so a single outlier at t[0] cannot skew pass 0.
    std::vector<double> ph;
    ph.reserve(t.size());
    for (double v : t) ph.push_back(std::remainder(v - t[0], period));
    std::nth_element(ph.begin(), ph.begin() + ph.size() / 2, ph.end());
    at = t[0] + ph[ph.size() / 2];
  }
  for (int pass = 0; pass < 3; pass++) {  // straight line through (cycle number, start), without the strays
    double n = 0, sk = 0, st = 0, skk = 0, skt = 0;
    const double tol = pass == 0 ? 40.0 : 20.0;
    for (double v : t) {
      const double k = std::round((v - at) / period);
      if (std::fabs(v - at - k * period) > tol) continue;
      n++, sk += k, st += v, skk += k * k, skt += k * v;
    }
    if (n < 2 || n * skk == sk * sk) return Rhythm{};
    period = (n * skt - sk * st) / (n * skk - sk * sk);
    at = (st - period * sk) / n;
    out.found = int(n);
  }
  // Sanity-clamp wild period estimates caused by heavy bank drops (AR8030 crystal is well within +-1 us of 5633.9).
  if (period < 5632.9 || period > 5634.9) period = 5633.9;
  for (double v : t) {
    const double e = std::fabs(v - at - std::round((v - at) / period) * period);
    if (e <= 20) out.worst = std::max(out.worst, e);
  }
  out.at = at, out.period = period, out.level = strength;
  return out;
}

}  // namespace solo

// The whole of it on a thread of its own: listen for the air unit, answer it, hand on its pictures.
class Solo {
public:
  struct Status {
    enum State { Off, Waiting, Opening, Listening, Linked, Error };
    State state = Off;
    std::string detail;  // Error: what is missing or wrong
    uint64_t replies = 0, pictures = 0;
    double read = 0;  // share of the air unit's blocks that were read, over the last second
    int rate = -1;      // the MCS of the last second's video; -1: none
    uint64_t lost = 0;  // pictures damaged since the start
    double mbits = 0;  // of video, over the same
    int mhz = 0;       // the frequency listened to, or linked on
    int narrow = 0;  // the replies' frames are 10 or 5 MHz wide, 0: as they are (set_narrow)
    bool foreign = false;  // an air unit heard here is bound to another receiver
  };

  ~Solo() {
    stop();
    wait_built();
  }

  // adapter_free: whether the adapter may be opened yet (the app's radio closes it first).
  // anyway: reply even with no air unit heard (a test of the adapter alone).
  bool start(const std::string &dir, ar8030::VideoStream::Sink sink, std::function<bool()> adapter_free,
             bool anyway = false) {
    stop();
    // stream2nb.bin can also move a reply to the channel above at 10 MHz (set_narrow).
    _prog = solo::load(dir + "stream2nb.bin", 4096);
    _can_narrow = !_prog.empty();
    _hook_code = solo::load(dir + "dispatch.bin", 4096);
    wait_built();
    _sets.clear(), _own_done.clear(), _own_busy.clear();
    {
      std::lock_guard<std::mutex> l(_bind_m);
      _bind.cancel();
    }
    _foreign = false;
    _own_id = 0;
    parse_id(receiver_id(dir), _own_id);
    // The value the replies' training signal carries is the air unit's (reply_make.h training_id): the last one heard is
    // kept, so that an air unit that still has our link is answered before it says its address again.
    {
      const std::vector<uint8_t> was = solo::load(dir + "air.id", 8);
      _training = was.size() == 4 ? kp::reply::training_id({was[0], was[1], was[2], was[3]}) : anyway ? 0 : -1;
    }
    _wide = _want_width == 10, _forty = _want_width == 40, _twenty = _want_width == 20 || _forty;
    _unwedge_us = 100;  // always start fresh at 100 us; never let a prior session's fallback poison 20 MHz
    const char *missing = _prog.empty() ? "stream2nb.bin" : _hook_code.empty() ? "dispatch.bin" : nullptr;
    if (missing) {
      set(Status::Error, dir + missing + " is missing");
      return false;
    }
    if (!_own_id) {
      set(Status::Error, dir + "device.id is missing: there is no receiver ID");
      return false;
    }
    _dir = dir, _anyway = anyway, _quit = false;
    {
      std::lock_guard<std::mutex> l(_m);
      _status = {Status::Waiting};
    }
    _thread = std::thread([this, sink, adapter_free] {
      // (raised priority, as the analog radio's threads have. Not held to the fast cores as those are: this phone has two,
      // and all of fpvOS's threads on them wait for each other. The threads this one starts take the priority after it.)
      kp::boost_thread("fpvOS radio");
      run(sink, adapter_free);
    });
    return true;
  }
  std::function<std::string()> note;  // set before start(): added to each line of the log
  std::function<void(const uint8_t *, size_t)> telemetry;  // set before start(): the air unit's, as it arrives
  void want_key() { _stuck = true; }  // the pictures have stopped: urgent
  // The air unit's frequency (one of kFpvosChannels), or 0: look for it. Any time; while linked it is taken up at the
  // end of the stretch under way (10 s at most).
  // (only a change is taken: the app says it again with every other setting, also while a move is under way)
  void set_channel(int mhz) {
    if (_app_mhz.exchange(mhz) != mhz) _want_mhz = mhz, _move_mhz = 0;
  }
  // Move the air unit to another channel, and follow it: told over the link as the goggles do (the sky commands 0x29,
  // the channels it may use, then 0x21, go to one), then listened for there. From a 5 MHz link on CH1..CH11.
  // (the app's own channel stays as it was: it takes the new one up only once the air unit is heard there)
  void move_to(int mhz) { _move_mhz = mhz, KP_LOGI("fpvos: move to %d MHz asked (listening at %d, wide %d)", mhz, _mhz.load(), int(_wide)); }
  // The air unit's transmit power (ar8030::Link::set_air_power, 0: as it is) and whether it may go to low power while
  // disarmed (0, 1, -1: as it is). Said to it while linked, where its own reports show otherwise. Any time.
  void set_air(int power, int standby) { _set_power = power, _set_standby = standby; }
  // The air unit's video mode, "<width>x<height>x<fps>" ("": as it is). Said three times, once: its picture shows
  // whether it took it. Any time.
  void set_mode(const std::string &mode) {
    std::lock_guard<std::mutex> l(_mode_m);
    _mode = mode, _mode_tries = 0;
  }
  // How the air unit shares the link: 0 low delay (Race), 2 more of it for the picture (Wing); -1: as it is.
  void set_share(int share) { set_air_setting(fpvos::kSetStrategy, share < 0 ? fpvos::kAirSetUnset : share); }
  // Link profile (fpvos::LinkProfile), max MCS (-1: no limit), and strips (1: off, 2..4).
  void set_link(int profile, int max_mcs, int strips) {
    _set_profile = profile;
    _set_max_mcs = max_mcs;
    set_strips(strips);
  }
  // Camera/encoder air unit setting (fpvos::AirSetId). value == fpvos::kAirSetUnset ("Keep"): do not send.
  void set_air_setting(int id, int32_t value) {
    if (id < 0 || id >= fpvos::kAirSetCount) return;
    std::lock_guard<std::mutex> l(_air_set_m);
    _air_want[size_t(id)] = value;
  }
  // Enable Auto Hop on the air unit (0x29 channel list + 0x21 with hop=1).
  void set_auto_hop() { _auto_hop = true; }
  // How many strips each picture is to come in (1: whole pictures; 2-4: each strip for a decoder of its own). Asked of
  // an air unit that says it can; it goes back to whole ones when the link drops, and is asked again. Any time.
  void set_strips(int n) { _set_strips = n < 1 ? 1 : n > ar8030::kStripsMost ? ar8030::kStripsMost : n; }
  // Our receiver ID (own_id.h): an air unit is bound to one, and takes no other's replies. It is the device's own,
  // worked out from <dir>device.id (written by the app: something that stays with this phone or PC), unless one was
  // set by hand (<dir>receiver.id). "": there is neither. A change is taken up at the next start().
  static std::string receiver_id(const std::string &dir) {
    const std::vector<uint8_t> kept = solo::load(dir + "receiver.id", 16);
    uint32_t id = 0;
    if (parse_id(std::string(kept.begin(), kept.end()), id)) return format_id(id);
    const std::vector<uint8_t> device = solo::load(dir + "device.id", 256);
    if (device.empty()) return {};
    uint32_t h = 2166136261u;  // (FNV-1a)
    for (uint8_t c : device) h = (h ^ c) * 16777619u;
    // (an install that had own/recorded.id keeps the ID it had, which its air unit may be bound to)
    const std::vector<uint8_t> rec = solo::load(dir + "own/recorded.id", 16);
    if (rec.size() == 4) {
      uint16_t tail = uint16_t(h ^ (h >> 16));
      if (tail == uint16_t(rec[2] << 8 | rec[3])) tail ^= 1;
      h = uint32_t(rec[0]) << 24 | uint32_t(rec[1]) << 16 | tail;
    }
    if (h == 0 || h == 0xffffffffu) h = 1;
    return format_id(h);
  }
  // Back to the device's own.
  static void forget_receiver_id(const std::string &dir) { std::remove((dir + "receiver.id").c_str()); }
  // 8 hex digits, not all zeros or ones. False: not that, or it cannot be written.
  static bool set_receiver_id(const std::string &dir, const std::string &hex) {
    uint32_t id = 0;
    if (!parse_id(hex, id)) return false;
    FILE *f = std::fopen((dir + "receiver.id").c_str(), "wb");
    if (!f) return false;
    const std::string s = format_id(id);
    const bool ok = std::fwrite(s.data(), 1, s.size(), f) == s.size();
    std::fclose(f);
    return ok;
  }
  static bool parse_id(const std::string &s, uint32_t &id) {
    if (s.size() < 8 || s.find_first_not_of("0123456789abcdefABCDEF") < 8 ||
        s.find_first_not_of(" \r\n", 8) != std::string::npos)
      return false;
    const uint32_t v = uint32_t(std::stoul(s.substr(0, 8), nullptr, 16));
    if (v == 0 || v == 0xffffffffu) return false;
    id = v;
    return true;
  }
  static std::string format_id(uint32_t id) {
    char out[9];
    std::snprintf(out, sizeof out, "%08x", unsigned(id));
    return out;
  }
  // Pair with the air unit whose bind button is then held: it saves our receiver ID (receiver_id).
  // Stays open for 120 s (fpvos::kBindWindowMs); called again while running, cancels. Tunes to CH11 (5839 MHz)
  // if needed and moves the air unit back after pairing succeeds. Not at 10 MHz.
  void bind() {
    std::lock_guard<std::mutex> l(_bind_m);
    const int64_t t = now_ms();
    _bind.step(t);
    if (_bind.state == fpvos::BindState::Running) {
      _bind.cancel();
      _bind_return = 0;
    } else {
      const int cur = _mhz.load();
      _bind_return = cur;
      _bind.open(t);
      if (!_wide && cur != 0 && cur != kFpvosHome) _want_mhz = kFpvosHome;
    }
  }
  int bind_left() {  // seconds; 0: not pairing
    std::lock_guard<std::mutex> l(_bind_m);
    const int64_t t = now_ms();
    _bind.step(t);
    return _bind.left_s(t);
  }
  std::string bind_state() {
    std::lock_guard<std::mutex> l(_bind_m);
    _bind.step(now_ms());
    return _bind.name();
  }
  bool can_bind() const { return true; }
  int sys_fd = -1;  // set before start(): the adapter, as Android opened it
  uint64_t banks() const { return _banks; }  // heard so far: that the adapter is alive
  void set_width(int mhz) { _want_width = mhz; }  // 5, 10, 20 or 40 MHz
  // Replies 10 MHz wide, for more of their power where the air unit listens (docs/adapter-low-level.md). Only while a
  // picture is coming; back to the usual ones when it stops. Not on a 10 MHz link. Any time.
  void set_narrow(int mhz) { _want_narrow = mhz == 10 || mhz == 5 ? mhz : 0; }
  void stop() {
    if (!_thread.joinable()) return;
    _quit = true;
    _thread.join();
    set(Status::Off);
  }
  bool running() const { return _thread.joinable(); }
  Status status() {
    Status s;
    WifiVideo::Status vs;
    {
      std::lock_guard<std::mutex> l(_m);
      s = _status;
      if (_video) vs = _video->status();
    }
    s.pictures = _pictures;
    s.replies = _replies;
    s.read = vs.read;
    s.mbits = vs.mbits;
    s.rate = vs.rate;
    s.lost = vs.lost;
    s.mhz = _mhz;
    s.narrow = _narrowed;
    s.foreign = _foreign;
    return s;
  }

private:
  void set(Status::State state, const std::string &detail = {}) {
    std::lock_guard<std::mutex> l(_m);
    _status.state = state, _status.detail = detail;
  }
  bool pause(int ms) {
    for (; ms > 0 && !_quit; ms -= 100) solo::nap(100);
    return !_quit;
  }

  void run(const ar8030::VideoStream::Sink &sink, const std::function<bool()> &adapter_free) {
    while (!_quit && !adapter_free()) solo::nap(100);
    {
      std::lock_guard<std::mutex> l(_m);
      _video = std::make_unique<WifiVideo>();
    }
    _pictures = 0, _replies = 0, _refreshes = 0, _want_key = false, _stuck = false;
    _restarts = 0, _restart_ms = 0, _drift_us = 0, _period_ns = 0;
    _said = 0, _air = {}, _air_power = {}, _air_settings = {}, _re_send_mode = false;
    _runs_copies = 0, _runs_still = 0, _runs_damage = 0, _copies_at = 0;
    _video->stuck = [this] { _copies_at = now_ms(); };
    _video->note = [this] {  // (the log: how far the replies are, and the runs of them played for a keyframe)
      return "; " + std::to_string(_mhz.load()) + " MHz, looks " + std::to_string(_looks.load()) + " (last " +
             std::to_string(_look_ms.load()) + " ms), replies " + std::to_string(_replies.load()) + ", keyframe runs " + std::to_string(_refreshes.load()) + " (only copies " + std::to_string(_runs_copies.load()) + ", no picture " +
             std::to_string(_runs_still.load()) + ", damage " + std::to_string(_runs_damage.load()) + "), commands " +
             std::to_string(_said.load()) + ", IGI " + std::to_string(_igi.load()) + ", level " +
             std::to_string(_level.load()) +
             (note ? note() : std::string()) + ", restarts " + std::to_string(_restarts.load()) + " (last " +
             std::to_string(_restart_ms.load()) + " ms off the air), timing " + std::to_string(_drift_us.load()) +
             " us out, cycle " + std::to_string(_period_ns.load()) + " ns";
    };
    // Fast proportional AGC across the full RTL8822B LNA range (0x20..0x68; previously floored at 0x3B which threw away
    // ~27 dB of sensitivity and crawled at -3 dB / 0.56 s). Target level 260 with [150, 380] deadband so steady signals
    // generate zero EP0 IGI writes while movement/fades recover within ~90-180 ms.
    _video->heard = [this](float level) {
      _level_sum += level / 16;
      _heard_ms = now_ms();
      if (++_level_n < 16) return;  // (~90 ms of bursts)
      const int avg = int(_level_sum / _level_n);
      _level = avg;
      if (avg > 380 || avg < 150) {
        const double ratio = std::max(avg, 10) / 260.0;
        const int step = std::clamp(int(std::lround(20.0 * std::log10(ratio))), -12, 16);
        if (step != 0) _igi = std::clamp(_igi.load() + step, 0x20, 0x68);
      }
      _level_sum = 0, _level_n = 0;
    };
    // What the air unit says of the link (air_state.h). The sender acts on it: see _link_events.
    _link = {}, _link_events = 0, _link_said = -1, _air_pairing = -1, _taken_once = false;
    _video->control = [this](const uint8_t *m, size_t n) {
      fpvos::AirSays says;
      const kp::reply::Identity who = ground();
      if (!fpvos::read_control(m, n, {who[0], who[1], who[2], who[3]}, says)) return;
      _link.us = {who[0], who[1], who[2], who[3]};
      const bool binding = is_binding();
      _link.binding = binding;
      const fpvos::AirState::Event e = _link.heard(says);
      _air_pairing = says.pairing;
      _foreign = _link.foreign;
      // (the replies are made for this air unit: ours, or the only one heard so far)
      if (_training < 0 || (_link.have_air && says.air == _link.air)) {
        const int is = kp::reply::training_id(says.air);
        if (is != _training) {
          _training = is;
          if (FILE *f = std::fopen((_dir + "air.id").c_str(), "wb")) {
            std::fwrite(says.air.data(), 1, says.air.size(), f);
            std::fclose(f);
          }
        }
      }
      if (binding && !_link.binding) {  // the pairing is done: with us now
        {
          std::lock_guard<std::mutex> l(_bind_m);
          _bind.done(now_ms());
        }
        _link_events |= kLinkBound;
        KP_LOGI("fpvos: paired with the air unit");
      }
      if (e == fpvos::AirState::Event::Login) _link_events |= kLinkLogin;
      if (e == fpvos::AirState::Event::Taken) _link_events |= kLinkTaken, _taken_once = true;
      const int now = says.free | says.took_us << 1 | says.pairing << 2 | _link.foreign << 3;
      if (now != _link_said)
        KP_LOGI("fpvos: the air unit says: %s%s%s", says.took_us ? "it has taken us" : says.free ? "it has no link" : "it has a link",
                says.pairing ? ", pairing" : "", _link.foreign ? ", bound to another receiver (bind it to use it here)" : "");
      _link_said = now;
    };
    _video->telemetry = [this](const uint8_t *d, size_t n) {
      {
        std::lock_guard<std::mutex> l(_air_m);
        const std::string before = _air.air().info;
        _air.push(d, n);
        if (_air.air().info != before) KP_LOGI("fpvos: air unit's info: %s", _air.air().info.c_str());
      }
      if (telemetry) telemetry(d, n);
    };
    _strips_seen = 0;
    if (!_video->start(_dir + "wifi.layout", [this, &sink](const uint8_t *d, size_t n, bool key) {
          _pictures++;
          _got_at = now_ms();
          if (ar8030::Strip s; n && ar8030::strip_of(d, n, s)) {
            if (s.last) _strips_seen = s.index + 1;
          } else if (n) {
            _strips_seen = 1;
          }
          sink(d, n, key);
        }, [this] { _want_key = true; }, _wide ? 10 : _forty ? 40 : _twenty ? 20 : 5)) {
      set(Status::Error, _dir + "wifi.layout is missing");
      return;
    }
    solo::Hook hook;
    if (!hook.apply(_hook_code)) {
      set(Status::Error, "cannot patch the adapter's firmware");
      return;
    }
    int failures = 0;  // in a row, each of a session that did not last
    while (!_quit) {  // again from opening the adapter when it fails
      const auto began = std::chrono::steady_clock::now();
      try {
        session();
      } catch (const std::exception &e) {
        KP_LOGW("fpvos: adapter: %s", e.what());
        set(Status::Error, e.what());
      }
      // MEASURED (S25 Ultra, 2026-12-13): one refused register read ended a session, and the fixed 3 s wait here, with
      // the app's 4 s stall watchdog closing the adapter in the middle of the reopening, made 6.6 s without a picture.
      // A failure after a session that lasted is tried again at once; only failures in a row are waited for.
      const bool lasted = std::chrono::steady_clock::now() - began > std::chrono::seconds(10);
      failures = lasted ? 0 : failures + 1;
      const int wait_ms = failures <= 1 ? 150 : failures == 2 ? 1000 : 3000;
      if (!pause(wait_ms)) break;
    }
    _video->stop();
  }

  void session() {
    using namespace wsdr;
    set(Status::Opening);
    if (_quit) return;
    Session s(std::make_shared<Logger>());
    OpenOpts o;
    o.pid = kPid8812bu;
    o.sys_fd = sys_fd;
    int last = fpvos_channel(_want_mhz) ? _want_mhz.load() : _found;  // where the air unit is, or was
    if (_wide) last = kFpvosHome;
    int tuned = last;
    o.channel = (_wide ? solo::kWideChannel : solo::wifi_channel(tuned)) + solo::channel_add();
    // 20 MHz: the signal reaches 13.5 MHz above the usual tuning, past a 20 MHz filter (simulated on w20long: no block
    // is read). A 40 MHz one with this channel its lower half holds it, centred 10 MHz up; 5 MHz is still read there.
    if (_twenty) o.bw = 40, o.offset = 1;
    s.open(o);
    Reg &r = s.reg();
    const auto set_up = [&] {  // (again after a change of channel)
      // The replies go out at the adapter's most: step 40 of 63 (about 20 dBm, 100 mW; a step is half a dB, about
      // 2 x dBm: Realtek's scale, NOT MEASURED here). Above it the amplifier distorts. Only about 14% of a reply's
      // frame lands in the air unit's band (the frame is 20 MHz wide, the reply 2.4), so a lower power would be
      // heard even less: it is not matched to the air unit's own power.
      s.radio()->SetTxPowerIndexOverride(-1);
      _calibrated = s.radio()->GetTxPowerState().mcs7_index;
      constexpr int step = 40;
      s.radio()->SetTxPowerIndexOverride(step);
      KP_LOGI("fpvos: replies at power step %d (the most, about 100 mW)", step);
      // 40 MHz (a 20 MHz link): the driver sets the baseband and leaves the MAC at 20 MHz, and the replies, 20 MHz
      // frames on the lower half, did not bring the air unit up (MEASURED, PC, 2026-12-23). The MAC is told as Linux's
      // rtw88 tells it: the 20 MHz frames' half (0x483: 2, the lower) and the radio's width (0x668 bits 8:7: 40).
      if (_twenty) {
        r.w8(0x0483, 2);
        r.w32(0x0668, (r.r32(0x0668) & ~0x180u) | 0x80u);
      }
      // (A test: the replies' power step by hand, FPVOS_TXSTEP=n in the "env" extra of the launch, to see whether the
      // receiver's stalls in the replies' time (MEASURED: the damaged banks lie in a 1.6..2 ms window of each cycle) go
      // with the transmit power.)
      if (const char *e = std::getenv("FPVOS_TXSTEP")) {
        s.radio()->SetTxPowerIndexOverride(std::atoi(e));
        KP_LOGI("fpvos: replies at power step %d by FPVOS_TXSTEP", std::atoi(e));
      }
      // a reply goes at its moment or is no use: it does not wait for the channel to fall quiet (the MAC's carrier sense,
      // which is another thing than the receiver's below, c.la.no_cca)
      s.radio()->SetCcaMode(true);
      for (uint16_t at : {0x0500, 0x0504, 0x0508, 0x050C}) r.w32(at, 0x00000010);  // no random wait before sending
      // (A test, off unless asked: FPVOS_TXAB=1. The driver sends a one-stream frame from chain A only (0x93c bits 31:20
      // = 0x001); this sends the same from both, 0x003. Up to 3 dB more if the two arrive in phase at the air unit, a loss
      // if they cancel. NOT measured: the logic map beside it, 0x940, is left as it was.)
      if (std::getenv("FPVOS_TXAB")) {
        r.w32(0x093c, (r.r32(0x093c) & 0x000fffffu) | 0x00300000u);
        KP_LOGI("fpvos: replies from both chains by FPVOS_TXAB (0x93c %08x)", r.r32(0x093c));
      }
      // (A test, off unless asked: FPVOS_NB=1 in the "env" extra of the launch. The adapter's baseband clock goes narrow, to
      // the link's width, 5 or 10 MHz, for both receiving and sending: a reply's frame then has more of its power in the
      // air unit's band. MEASURED on a PC, adapter alone: the raw stream then loses banks, 12% at 20 MS/s. The replies
      // played are the 20 MHz ones, which this does NOT suit: they go out stretched. Receive only, for now.)
      if (std::getenv("FPVOS_NB")) {
        s.radio()->FastSetBandwidth(_wide ? CHANNEL_WIDTH_10 : CHANNEL_WIDTH_5);
        // FPVOS_NB=2: the clocks only. MEASURED on a PC (adapter alone, 10 MS/s... 20 MS/s stream): the raw stream loses
        // 500..700 banks in 2 s whenever the baseband's small-bandwidth bit (0x8ac bits 7:6) is set, and loses none with the
        // clocks divided and that bit clear. The raw stream does not need the chip's own narrow decoder.
        if (std::atoi(std::getenv("FPVOS_NB")) == 2) r.w32(0x08ac, r.r32(0x08ac) & ~0xC0u);
        KP_LOGI("fpvos: adapter clock narrow, %d MHz, by FPVOS_NB=%s (0x8ac %08x)", _wide ? 10 : 5, std::getenv("FPVOS_NB"), r.r32(0x08ac));
      }
    };
    set_up();
    _mhz = tuned;

    StreamCfg c;
    c.la.rate_sel = _forty ? 1 : 2;
    const double bank_us = _forty ? 204.8 : 409.6;
    c.guard_us = fpvos::stream_guard_us(_forty);
    c.la.dma_type = kDmaBothPaths8822b;
    if (!_igi) _igi = Receiver::igi_for(5, false);
    c.la.igi = _igi;
    c.live_igi = &_igi;  // (followed while it streams: set from the bursts' level, see run())
    c.la.no_cca = true;
    c.la.dfir = _wide || _twenty ? 40 : 20;
    c.depth = 256;  // (the run itself posts more: below)
    c.drain_ms = 10;  // (a packet ships in ~40 us)
    c.keep_short = true;  // (a bank a packet short is taken with a hole: the decoder reads a hole as missing)
    // The program skips a bank it would start too late to ship whole before the ADC is back at it (matches Receiver kShipUsb3Us=180).
    c.drop_late = true;
    c.skip_late_us = fpvos::stream_skip_late_us(_forty);
    std::vector<uint8_t> steady = _prog;
    if (!solo::keep_to_the_plan(steady)) KP_LOGW("fpvos: the adapter's program is not the one expected");
    c.guest = steady.data(), c.guest_len = steady.size(), c.guest_at = 0x28000;
    // The adapter's receiver stalls while it sends a reply, and the program frees it this long after. MEASURED on the S25
    // Ultra at 2 ft (damaged bursts a second, over 45 s each): 2000 us 11.7, 500 us 6.9, 250 us 6.4, 100 us 0.9. At 2000 the
    // freed receiver came back a hundred us before the next burst and lost its start. (An engine takes a packet in 38..49 us.)
    c.rxdma_pulse_us = _unwedge_us;
    // (A test: FPVOS_UNWEDGE=us in the "env" extra of the launch. The reply's time stalls the adapter's receiver, and the
    // program frees it this long after: at 2000 us that is a hundred or so before the next burst.)
    if (const char *e = std::getenv("FPVOS_UNWEDGE")) {
      // (Under 80 us the program pulses the receiver all the time and the stream's framing goes: refused. MEASURED: 25 us.)
      c.rxdma_pulse_us = unsigned(std::min(2000, std::max(80, std::atoi(e))));
      _unwedge_us = c.rxdma_pulse_us;
      KP_LOGI("fpvos: the wedge is freed after %u us by FPVOS_UNWEDGE", c.rxdma_pulse_us);
    }
    Cpu8822b cpu(r);
    const uint32_t none[4] = {0, 0, 0, 0};
    cpu.dmem_write(0xA010, none, sizeof none);

    std::vector<uint8_t> frame = devourer::build_stream_radiotap(devourer::parse_tx_mode_str("MCS7/SGI"));
    const uint8_t hdr[24] = {0x40, 0, 0, 0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x02, 0x46, 0x50, 0x56, 0, 1,
                             0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0, 0};
    frame.insert(frame.end(), hdr, hdr + sizeof hdr);
    const size_t at = frame.size();
    frame.resize(at + solo::kBody);

    // After the last reply, the ones from `top` on again and again. The goggles brought the air unit up step by step,
    // and asked for the fastest rate (MCS 6) late in the join: played from the start again, it was taken back to the
    // slowest every five seconds. The early replies (`from` on) also ask for keyframes, so a run of them is played when
    // the picture needs one.
    const size_t count = _wide ? solo::kWideSet : solo::kJoin;
    const size_t from = 8;
    const size_t top = _wide ? count - solo::kWidePlain : 830;
    constexpr size_t kKeyRun = 29;                 // replies 8..36
    size_t run = 0;                                // of a keyframe run, still to send
    auto ran = std::chrono::steady_clock::now();

    // In banks of 409.6 us. While linked the adapter runs on and on (ten minutes, then it is set up afresh): its program
    // is told by how much to move its releases (REG 0x708), and says when its ADC began (REG 0x700). It is asked to
    // stop, never left: a run cut short leaves it going until its banks are done, nothing is received until then, and
    // the adapter can be left stuck. Fed to the decoder every kFed banks; the last kKept are kept for the rhythm, which
    // is looked at every kLook banks on a thread of its own.
    const uint32_t rate_scale = _forty ? 2u : 1u;
    const uint32_t kRun = 1464844u * rate_scale, kLook = 2441u * rate_scale, kStopIn = 100u * rate_scale;
    const uint32_t kSettle = 4u * kLook;  // (a run's first seconds always lose some)
    constexpr int kDirtyMax = 4;
    const size_t kFed = 25u * rate_scale, kKept = 800u * rate_scale;
    // (listening for the air unit; looking for it, a shorter glance at each channel first: a dozen bursts)
    const size_t kListen = 800u * rate_scale, kGlance = 160u * rate_scale;
    constexpr int kGlanced = 6;  // bursts in a glance that are worth listening to properly
    uint32_t arm = 0;
    std::chrono::steady_clock::time_point ended{};  // the stretch before (none: not set)
    solo::Rhythm air;
    double period = 5633.9, margin = 150000;  // us from now to the first release
    double learned = 0;  // the air unit's cycle as a long stretch's drift measured it (0: not yet)
    size_t next = 0;                           // the reply to send
    // The air unit drops the link after about a second without a reply, and bringing it up again costs seconds (it
    // starts at the slowest rate). So the replies go on while it is not heard (kUnheard looks, a second apart: it may
    // still hear), and a hiccup goes on where the replies were. Only after it has been away that long is it joined from
    // the first reply again.
    // It does not give up: the replies go on, on the last timing, for as long as it is away, so that it finds them there
    // the moment it can hear again. The looks go on too, and put the timing right once its bursts are seen.
    const int kUnheard = std::numeric_limits<int>::max();
    bool fresh = true;
    solo::WidthMeter meter;       // (10 MHz: the air unit's width, from its signal; by the receiving thread)
    std::atomic<int> width{0};    // ... 5 or 10 as last read, 0 not yet
    bool pairing = false;                      // (bind(): what was last sent was a pairing)
    bool held = false;
    int refused_runs = 0, stream_errors = 0;
    size_t misses = 0;  // listens in a row that heard nothing
    auto looked = std::chrono::steady_clock::now();
    // a move that has been said and not yet seen: from where, to where, when, and how often it has been tried
    // (so long for the air unit to be heard on the new channel, and so often said)
    constexpr auto kFollow = std::chrono::seconds(4);
    constexpr int kMoveTries = 3;
    // (the replies of each command, and the space between them: what has moved a P1 from here. 54 of each with no
    // space between did not)

    constexpr size_t kListReplies = 30, kMoveReplies = 90;
    constexpr auto kMoveGap = std::chrono::milliseconds(1000);
    int moved_from = 0, moved_to = 0, move_tries = 0;
    std::chrono::steady_clock::time_point moved_at{};

    // A search: the air unit, close by, is also heard on channels beside its own (seen: on 5805 with it on 5839).
    // After a first hit every channel is listened on (left: how many are still to come), and the strongest (best) is
    // the one taken up (pick).
    int left = 0, best = 0, pick = 0;
    float best_level = 0;
    // Persists across retime restarts (a width switch 5->20->40 MHz triggers retime 1; resetting choice on retime
    // would reset _want_mhz to 5 and immediately send radio5!). Reset only on fresh link/channel change.
    fpvos::Switching choice;
    choice.reset(_forty ? 40 : _twenty ? 20 : 5);

    while (!_quit) {
      if (air.found < 20) {  // listen until the air unit is there
        set(Status::Listening);
        const int want = _want_mhz.load();
        int f = _wide ? kFpvosHome : fpvos_channel(want) ? want : last;
        const bool finding = !_wide && !fpvos_channel(want) && !_anyway;
        if (finding) {  // look for it: where it was, then every channel, and so round
          const size_t k = misses % (std::size(kFpvosChannels) + 1);
          if (k) f = kFpvosChannels[k - 1];
          if (pick) f = pick;
        } else {
          left = pick = 0;
        }
        if (f != tuned) {
          r.w8(0x0522, 0);
          s.tune(solo::wifi_channel(f) + solo::channel_add(), o.bw, o.offset);
          set_up();
          if (held) r.w8(0x0522, 0xff);
          tuned = f, _mhz = f;
        }
        // the air unit's bursts in so many banks (arm: the chip's time when they began)
        const auto hear = [&](size_t banks) {
          cpu.dmem_write(0xA010, none, sizeof none);
          // Give the guest program 8 extra banks of runway (1.6 ms at 40 MS/s, 3.2 ms at 20 MS/s) so a dropped
          // final bank cannot leave Stream8822b::run waiting 200 ms for a bank the guest will never send.
          c.guest_banks = banks + 8;
          c.depth = _forty ? 768 : 256;
          c.la.igi = _igi;
          c.rxdma_pulse_us = fpvos::listen_rxdma_pulse_us(_unwedge_us);  // S25 Ultra needs RX-DMA unwedge during receive-only listen too
          std::vector<float> heard;
          std::vector<uint32_t> seqs;
          std::vector<int16_t> one;
          Stream8822b listen(s, c);
          const StreamStats ls = listen.run([&](const uint8_t *bank, const BankInfo &bi) {
            one.clear(), keep(one, bank);
            heard.resize(heard.size() + solo::kPerBank);
            solo::powers(one.data(), heard.data() + heard.size() - solo::kPerBank);
            seqs.push_back(bi.seq), _banks++;
            return !_quit && bi.seq + 1 < banks;
          });
          if (!ls.error.empty()) {  // (once in a while the stream falls out of step: listened for again)
            KP_LOGW("fpvos: stream error while listening: %s", ls.error.c_str());
            if (s.port_reset()) throw std::runtime_error("USB port reset while listening");
            if (++stream_errors >= 4) throw std::runtime_error(ls.error);
            return solo::Rhythm{};
          }
          cpu.dmem_read(0xA110, &arm, 4);
          return solo::rhythm(heard, seqs, bank_us);
        };
        air = finding ? hear(kGlance) : solo::Rhythm{};
        if (finding) {  // (the log: how many channels have been looked at, and what the last took, retune and all)
          const auto now = std::chrono::steady_clock::now();
          _look_ms = int(std::chrono::duration<double, std::milli>(now - looked).count());
          looked = now, _looks++;
        }
        if (!finding || air.found >= kGlanced) air = hear(kListen);
        if (_quit) break;
        if (finding && !pick) {
          if (air.found >= 20) {
            KP_LOGI("fpvos: bursts on %d MHz, strength %.0f", tuned, double(air.level));
            if (!left) left = int(std::size(kFpvosChannels)) + 1, best = 0, best_level = 0;
            if (air.level > best_level) best = tuned, best_level = air.level;
          }
          if (left) {
            misses++;
            if (!--left) pick = best;
            continue;
          }
        }
        pick = 0;
        if (air.found < 20 && !_anyway) {
          // not followed: back to where it was, and said again (a channel with nobody on it is no link)
          if (moved_to && tuned == moved_to && std::chrono::steady_clock::now() - moved_at > kFollow) {
            const bool again = ++move_tries < kMoveTries;
            KP_LOGW("fpvos: the air unit did not follow to %d MHz: back to %d MHz%s", moved_to, moved_from,
                    again ? ", to say it again" : " and left there");
            _want_mhz = moved_from, _move_mhz = again ? moved_to : 0;
            if (!again) move_tries = 0;
            moved_to = 0, misses = 0;
            continue;
          }
          if (++misses >= 4) fresh = true;
          continue;
        }
        misses = 0, last = _found = tuned;
        if (moved_to && tuned == moved_to) {
          KP_LOGI("fpvos: the air unit followed to %d MHz", tuned);
          moved_to = 0, move_tries = 0;
        }
        if (air.found < 20) air.at = 0, air.period = period, air.found = 20;
        KP_LOGI("fpvos: air unit heard at %d MHz, every %.3f us", tuned, air.period);
        period = learned && std::fabs(air.period - learned) < 0.5 ? learned : air.period, margin = 150000;
        if (fresh) next = 0, fresh = false, width = 0, meter.reset(), choice.reset(_forty ? 40 : _twenty ? 20 : 5);
        if (!held) {
          if (!solo::frames_in_lower_half(r)) throw std::runtime_error("cannot link the adapter's transmit memory");
          held = true;
        }
        r.w8(0x0522, 0xff);  // hold
      }
      set(Status::Linked);

      const auto t0 = std::chrono::steady_clock::now();
      const uint32_t r0 = solo::read_again(r, 0x0568);
      const double base = arm + air.at + solo::kReleaseUs;
      const double cycles = std::ceil((double(int32_t(r0 - arm)) + margin - air.at - solo::kReleaseUs) / period);
      const uint32_t first = uint32_t(int64_t(base + cycles * period + 0.5));
      // (the cycle as the adapter's program counts it: whole us and 256ths, a us short so the 256ths can move either way)
      const uint32_t whole = uint32_t(period) - 1;
      const auto parts = [&](double p) { return uint32_t(std::clamp(std::lround((p - whole) * 256), 0L, 65535L)); };
      const uint32_t plan[4] = {first, 0, whole, 0};
      const uint32_t frac[2] = {parts(period), 0};
      const int off = solo::offset_of(tuned);
      cpu.dmem_write(0xA010, plan, sizeof plan);
      cpu.dmem_write(0xA024, frac, sizeof frac);
      c.guest_banks = kRun;

      // The releases: the k-th is `origin + k * step` us after r0, which the PC's clock reached at `zero`.
      std::mutex pm;
      auto zero = t0;
      double origin = double(first - r0), step = whole + frac[0] / 256.0;
      const auto host = [](double us) { return std::chrono::microseconds(int64_t(us)); };

      // one frame a cycle, 1 ms after the release before it; not before the capture runs: loading it writes into
      // transmit memory
      std::atomic<bool> stop{false}, running{false}, ending{false};
      std::atomic<int> refused{0};
      std::atomic<int> worst_late{0}, very_late{0};  // how late the sender woke (us), and times over 2 ms
      std::atomic<int> worst_send{0};  // the longest a reply took to hand to the adapter (us)
      // (diagnosis: how many replies were slow to hand over)
      std::atomic<int> sends{0}, slow_sends{0};
      std::thread sender([&] {
        // (it sleeps nearly all the time and has a few milliseconds when it wakes: ahead of every other thread)
        if (setpriority(PRIO_PROCESS, gettid(), -19)) KP_LOGW("fpvos: no top priority for the replies");
        try {
        std::vector<uint8_t> said;  // the replies that carry a command, while they are being sent
        int moving = 0, move_step = 0, hop_step = 0;  // (move_to() / auto_hop: which of its two commands is next)
        size_t said_at = 0;
        std::vector<uint8_t> move_next, hop_next;  // (waiting while the channel list is taken in)
        std::chrono::steady_clock::time_point list_said{}, hop_list_said{};
        // A study (env FPVOS_SAY=15=a.bin+25=b.bin, the files' paths): each file's replies once, so many seconds after the
        // joining. FPVOS_SAY_GATE=1: a file is sent only while pictures are coming (one within 0.7 s).
        // (the plan may also be the one line of the file say.txt beside the layouts, read when a run starts: the env extra
        // reaches the engine only at the next open of the adapter. A plan from the file always waits for pictures.)
        std::string say_plan = std::getenv("FPVOS_SAY") ? std::getenv("FPVOS_SAY") : "";
        bool say_gate = std::getenv("FPVOS_SAY_GATE") != nullptr;
        if (say_plan.empty()) {
          const std::vector<uint8_t> f = solo::load(_dir + "say.txt", 4096);
          say_plan.assign(f.begin(), f.end());
          while (!say_plan.empty() && (say_plan.back() == '\n' || say_plan.back() == '\r' || say_plan.back() == ' ')) say_plan.pop_back();
          if (!say_plan.empty()) say_gate = true;
        }
        const char *say = say_plan.empty() ? nullptr : say_plan.c_str();
        std::chrono::steady_clock::time_point joined{};
        while (!running && !stop) solo::nap(1);
        constexpr auto kStill = std::chrono::milliseconds(2500);
        // (a join takes some 5.5 s: the first tries close on one another, then seldom)
        constexpr int kQuickRejoins = 3;
        constexpr auto kRejoinSoon = std::chrono::seconds(8), kRejoinEvery = std::chrono::seconds(15);
        int rejoins = 0;  // since the last picture
        constexpr size_t kVideoBy = 450;  // replies: some 2.5 s of the join, by when video has been coming
        constexpr auto kAskFirstEvery = std::chrono::seconds(2);
        std::chrono::steady_clock::time_point asked_first{}, started{};
        // A study of the move (env): FPVOS_MOVE_WAIT=15: a move waits until the picture has been steady so many
        // seconds. FPVOS_MOVE_TO=5805,5839: those moves are asked for one after the other, without a tap, each once the
        // picture has been steady FPVOS_MOVE_WAIT seconds; a move that fails ends it. FPVOS_SEQ=40: the first number.
        const auto move_wait = std::chrono::seconds(std::getenv("FPVOS_MOVE_WAIT") ? std::atoi(std::getenv("FPVOS_MOVE_WAIT")) : 0);
        static bool studied = false;  // (once a process: a run starts again after every change of channel)
        static const char *move_plan = std::getenv("FPVOS_MOVE_TO");
        if (const char *e = std::getenv("FPVOS_SEQ"); e && !studied) _own_seq = (std::atoi(e) - 16 + 224) % 224;
        studied = true;
        const int64_t began = now_ms();
        int64_t move_said = 0;  // (now_ms) the move command's first copy
        int in_place = 0;       // how often the move has been said without leaving the channel
        auto steady_since = std::chrono::steady_clock::now();
        uint64_t pictured = _pictures;
        // The link-up sequence, once the air unit has taken us: the step to say next (-1: none), one every 250 ms.
        int up_step = -1, return_to = 0, camera_asks = 0, start_asks = 0;
        std::chrono::steady_clock::time_point up_at{}, up_wait{}, start_at{};
        auto pictured_at = std::chrono::steady_clock::now();
        // (narrow replies: armed in the adapter's program once the picture has been steady a while)
        constexpr auto kSteady = std::chrono::seconds(5);
        constexpr auto kNarrowStill = std::chrono::milliseconds(1000);
        auto narrow_from = std::chrono::steady_clock::now() + kSteady;
        std::chrono::steady_clock::time_point narrow_said{};
        std::chrono::steady_clock::time_point word_at{};
        uint32_t narrow_words = 0;
        _narrowed = 0;
        int wide_tail = 0;  // replies still to go wide after something said: its last ones are still queued
        std::chrono::steady_clock::time_point key_asked{};
        int key_slot = 0;  // of the keyframe request last said
        // The rate and the width asked of the air unit (switching.h): choice persists across retime restarts.
        std::map<std::string, std::vector<uint8_t>> rates;  // the built replies, by "ask6"/"hold6"
        const std::vector<uint8_t> *rate_hold = nullptr, *rate_ask = nullptr;
        std::chrono::steady_clock::time_point chosen_at{};
        int rates_at = 0, pending_width = 0, shown_mcs = -1;
        const auto rate_bank = [&](const std::string &name) -> const std::vector<uint8_t> * {
          const auto have = rates.find(name);
          if (have != rates.end()) return &have->second;
          std::vector<uint8_t> made;
          if (own_command(name, &made) != 1) return nullptr;
          return &(rates[name] = std::move(made));
        };
        const auto say_command = [&](const std::string &name) {
          said.clear();
          said_at = 0;
          if (own_command(name, &said) != 1) {
            KP_LOGW("fpvos: the %s command cannot be made", name.c_str());
            return;
          }
          // Cap to 4x kCommandNumbers (32 replies, ~180 ms) for reliable delivery without starving rate-control headers.
          said.resize(std::min(said.size(), fpvos::command_reply_cap(kCommandNumbers) * solo::kBody));
          KP_LOGI("fpvos: the %s command goes out (%zu replies)", name.c_str(), said.size() / solo::kBody);
          _said++;
        };
        for (size_t k = 0; !stop; k++) {
          std::chrono::steady_clock::time_point due;
          if (k) {
            std::lock_guard<std::mutex> l(pm);
            due = zero + host(origin + (double(k) - 1) * step + 1000);
            // (held up: take up at the next release. A reply sent late and another on its heels leaves one more waiting
            // in the adapter for good, which lets one go at each release: after a few of those it is full, and every
            // send waits)
            const double late = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - due).count();
            if (late > step / 2) k += size_t(std::ceil(late / step)), due += host(std::ceil(late / step) * step);
          }
          if (k && !stop) std::this_thread::sleep_until(due);  // (the frame has until the next release to arrive)
          if (stop || ending) break;
          const auto now = std::chrono::steady_clock::now();
          // The replies for this channel and air unit (made once, some seconds: nothing is sent until they are there).
          const Frames joined_set = join_set(tuned);
          if (!joined_set || joined_set->empty()) {
            pictured_at = now;
            continue;
          }
          const std::vector<uint8_t> &bodies = *joined_set;
          if (k) {
            const int by = int(std::chrono::duration_cast<std::chrono::microseconds>(now - due).count());
            if (by > worst_late) worst_late = by;
            if (by > 2000) very_late++;
          }
          // A keyframe run costs a moment at the slowest rate and a burst of keyframes, which can lose a piece of the
          // stream by itself: at once only where the pictures have stopped (or none has come yet), seldom otherwise.
          // The air unit sending nothing but copies is the surest sign of a stop: it has not shown itself to end
          // without one.
          if (next < count) _stuck = false;  // (still joining: nothing to be said of a picture yet)
          // 10 MHz not there after a dozen seconds of asking: pair from the start
          const bool narrow = _wide && width.load() != 10;
          if (narrow && next > solo::kWideAsk + 600) next = 0;
          // (A fresh picture was once asked for by playing the join's first replies again. They are the join's: now and
          // then the air unit took them so, sent no more video, and sat at the slowest rate for good. Nothing early is
          // played while linked. Losses mend themselves, as the air unit refreshes its picture a part at a time. Only
          // where no new picture at all has come for kStill is it joined afresh, from the first reply and to the end.)
          if (_pictures != pictured) pictured = _pictures, pictured_at = now, rejoins = 0;
          // The first picture is another matter: it needs a keyframe, the join's own requests for one come before the
          // air unit has any video to send, and there is no picture to lose by asking. So until one has come, and once
          // the video is under way, it is asked for; the join then goes on from where it was.
          // Ahead of that, the air unit is told to start its video (the order of a link: login, start video, width,
          // keyframe): after a login an air unit may hold its video back until told. The goggles were not seen to say
          // it to a P1, which sends without; so it is said only where no picture has come by then, a rejoin included.
          // (Made while the join is still early, as a command takes seconds. Each time with a new number.)
          if (!_wide && next < count && (!_pictures || rejoins) && now - pictured_at > kStill && next >= kVideoBy / 3) {
            _own_kind = off == 4 ? "" : std::to_string(off), _own_mhz = tuned;
            if (next < kVideoBy)
              (void)own_command("start", nullptr);
            else if (!run && said_at >= said.size() / solo::kBody && now - started > kAskFirstEvery) {
              if (std::vector<uint8_t> start = twice_through("start"); !start.empty()) {
                said = std::move(start), said_at = 0, started = now;
                forget_command("start");
                KP_LOGI("fpvos: no picture yet: the air unit is told to start its video");
              }
            }
          }
          if (!_wide && !run && !_pictures && next >= kVideoBy && next < count && now - asked_first > kAskFirstEvery &&
              said_at >= said.size() / solo::kBody)
            run = kKeyRun, asked_first = now, _refreshes++;
          if (!_wide && next >= count && now - pictured_at > kStill &&
              now - ran > (rejoins < kQuickRejoins ? kRejoinSoon : kRejoinEvery))
            next = 0, ran = now, rejoins++, _refreshes++,
            KP_LOGW("fpvos: no picture for %lld ms: joining again from the first reply (%d since the last picture)",
                    (long long)std::chrono::duration_cast<std::chrono::milliseconds>(now - pictured_at).count(), rejoins);
          if (_got_at < began || now - pictured_at >= kStill) steady_since = now;  // (a picture of this run)
          if (move_plan && *move_plan && !_move_mhz && !_wide && next >= count && now - steady_since > move_wait) {
            char *rest = nullptr;
            const int to = int(std::strtol(move_plan, &rest, 10));
            move_plan = rest && *rest == ',' ? rest + 1 : nullptr;
            KP_LOGI("fpvos: study: move to %d MHz asked at %d MHz", to, tuned);
            if (fpvos_channel(to)) _move_mhz = to;
          }
          // (widened: once there is a picture, with replies made for that link's frequencies)
          // (a move is begun only while pictures come: before that the air unit is not linked and does not take it)
          const bool move_now = _move_mhz && !_wide && !run && (move_step || (_pictures > 0 && now - pictured_at < kStill && now - steady_since >= move_wait));
          if ((((_wide ? !narrow && _pictures > 0 : next >= count) && !run && (!_move_mhz || _wide) &&
                (!_narrowed || now - pictured_at < kStill)) ||
               move_now) && said_at >= said.size() / solo::kBody) {
            _own_kind = _wide ? "10" : off == 4 ? "" : std::to_string(off);
            _own_mhz = tuned;
            const int to = _move_mhz;
            static thread_local int64_t move_logged = 0;
            if (to && now_ms() - move_logged > 500) move_logged = now_ms(), KP_LOGI("fpvos: move to %d: step %d, tuned %d, kind '%s', own %d", to, move_step, tuned, _own_kind.c_str(), int(_training >= 0));
            if (to != moving) moving = to, move_step = 0;
            if (to && to == tuned) _move_mhz = 0;
            else if (to && !move_step) {
              // Both are made before either goes out, so the space between them is kMoveGap and not the seconds a
              // command takes to make.
              const std::string names[2] = {"list" + std::to_string(to), "move" + std::to_string(to)};
              std::vector<uint8_t> two[2];
              int made[2] = {1, 1};
              for (int i = 0; i < 2; i++) made[i] = own_command(names[i], &two[i]);  // (0: being made: asked again)
              if (made[0] == 1 && made[1] == 1) {
                const size_t want[2] = {kListReplies, kMoveReplies};
                for (int i = 0; i < 2; i++) {
                  std::vector<uint8_t> &to_say = i ? move_next : said;
                  to_say = two[i];
                  // (played over until it lasts as long)
                  while (!two[i].empty() && to_say.size() < want[i] * solo::kBody) to_say.insert(to_say.end(), two[i].begin(), two[i].end());
                  to_say.resize(std::min(to_say.size(), want[i] * solo::kBody));
                  forget_command(names[i]);  // (asked again: made again, with a new number, as the goggles do)
                }
                said_at = 0, move_step = 1, list_said = now, KP_LOGI("fpvos: the %s command goes out, picture steady for %lld ms", names[0].c_str(), (long long)std::chrono::duration_cast<std::chrono::milliseconds>(now - steady_since).count());
              } else if (made[0] < 0 || made[1] < 0) {
                _move_mhz = 0, KP_LOGW("fpvos: the air unit cannot be moved from here (the commands cannot be made)");
              }
            } else if (to && move_step == 1) {
              if (now - list_said >= kMoveGap)
                said = move_next, said_at = 0, move_step = 2, move_said = now_ms(), KP_LOGI("fpvos: the move%d command goes out", to);
            } else if (const auto step = to ? solo::move_next_step(now_ms() - move_said, now_ms() - _got_at) : solo::MoveNext::Stay;
                       to && step == solo::MoveNext::Stay) {
              // (both said: the plain replies go on until the air unit has gone)
            } else if (to && step == solo::MoveNext::Again) {
              const bool again = ++in_place < kMoveTries;
              KP_LOGW("fpvos: still at %d MHz %lld ms after the move%d command%s", tuned, (long long)(now_ms() - move_said), to,
                      again ? ": said again from here" : ": left here");
              move_step = 0;
              if (!again) _move_mhz = 0, moving = 0, in_place = 0, move_plan = nullptr;
            } else if (to) {  // it has gone: after it
              KP_LOGI("fpvos: the picture at %d MHz stopped %lld ms after the move%d command", tuned,
                      (long long)(_got_at - move_said), to);
              moved_from = tuned, moved_to = to, moved_at = std::chrono::steady_clock::now(), moving = 0, in_place = 0;
              _want_mhz = to, _move_mhz = 0;
              KP_LOGI("fpvos: the move has been said: listening at %d MHz", to);
            } else if (pending_width) {
              // Open8030 takes link width from port-0 radio command 9 (radio5/radio20/radio40); host 0x24 is ignored.
              // Port-0 radio width commands have no air_seq number, so keep the built waveform cached instead of
              // rebuilding it (0.2-0.5 s CPU) on every retry during a width switch.
              const std::string name = "radio" + std::to_string(pending_width);
              if (std::vector<uint8_t> ask = twice_through(name); !ask.empty()) {
                said = std::move(ask), said_at = 0, pending_width = 0;
                KP_LOGI("fpvos: %s asked (%d MHz wanted)", name.c_str(), choice.wants_width());
              }
            } else if (_auto_hop && !_wide && !hop_step) {
              const std::string names[2] = {"list5740,5770,5805,5839", "hop" + std::to_string(tuned)};
              std::vector<uint8_t> two[2];
              int made[2] = {own_command(names[0], &two[0]), own_command(names[1], &two[1])};
              if (made[0] == 1 && made[1] == 1) {
                const size_t want[2] = {kListReplies, kMoveReplies};
                for (int i = 0; i < 2; i++) {
                  std::vector<uint8_t> &to_say = i ? hop_next : said;
                  to_say = two[i];
                  while (!two[i].empty() && to_say.size() < want[i] * solo::kBody) to_say.insert(to_say.end(), two[i].begin(), two[i].end());
                  to_say.resize(std::min(to_say.size(), want[i] * solo::kBody));
                  forget_command(names[i]);
                }
                said_at = 0, hop_step = 1, hop_list_said = now;
                KP_LOGI("fpvos: auto hop: sending channel list");
              } else if (made[0] < 0 || made[1] < 0) {
                _auto_hop = false;
              }
            } else if (hop_step == 1) {
              if (now - hop_list_said >= kMoveGap) {
                said = std::move(hop_next), said_at = 0, hop_step = 0, _auto_hop = false;
                KP_LOGI("fpvos: auto hop: enabled from %d MHz", tuned);
              }
            } else if (const int slot = _wide ? -1 : keyframe_slot(key_slot);
                       slot >= 0 && (_stuck || now - pictured_at >= kKeyEvery) && now - key_asked >= kKeyEvery) {
              // (lost pictures: with the air unit's refresh by parts no other keyframe comes unasked)
              said = keyframe_replies(slot), said_at = 0, key_slot = slot, key_asked = now, _stuck = false, _refreshes++;
              KP_LOGI("fpvos: no picture for %lld ms: keyframe asked for (%d)",
                      (long long)std::chrono::duration_cast<std::chrono::milliseconds>(now - pictured_at).count(), slot);
            } else if (const std::string name = unsaid(now, next >= count && !_move_mhz && (_taken_once || _pictures > 0)); !name.empty()) {
              say_command(name);
              // (asked again it needs a new number: made again. Only now it has been taken to be said.)
              forget_command(name);
            }
          }
          if (say && !_wide && next >= count) {
            if (joined == std::chrono::steady_clock::time_point{}) joined = now;
            char *path = nullptr;
            const double when = std::strtod(say, &path);
            const bool flowing = !say_gate || now_ms() - _got_at.load() < 700;
            if (path != say && *path == '=' && std::chrono::duration<double>(now - joined).count() >= when && flowing &&
                !run && said_at >= said.size() / solo::kBody) {
              const char *end = std::strchr(++path, '+');  // (files are joined with +, as the env extra splits at commas)
              const std::string file(path, end ? size_t(end - path) : std::strlen(path));
              said = solo::load(file, 4u << 20), said_at = 0;
              KP_LOGI("fpvos: say %.0f s after the joining: %zu replies from %s", when, said.size() / solo::kBody, file.c_str());
              say = end ? end + 1 : nullptr;
            }
          }
          if (const int events = _link_events.exchange(0); events && !_wide) {
            // It has no link while we report one: join again from the first reply, and nothing said before counts.
            if ((events & kLinkLogin) && next >= count && !_move_mhz) {
              next = 0, run = 0, said.clear(), said_at = 0, up_step = -1, ran = now, _refreshes++;
              KP_LOGW("fpvos: the air unit has dropped the link: joining again from the first reply");
            }
            if (events & kLinkTaken) up_step = 0, up_wait = now;
            if (events & kLinkBound) return_to = _bind_return.exchange(0);
          }
          if (!_wide && _training >= 0 && now - chosen_at >= std::chrono::milliseconds(50)) {
            chosen_at = now;
            choice.set_profile(_set_profile.load());
            choice.set_max_mcs(_set_max_mcs.load());
            const bool linked = next >= count && !_move_mhz && up_step < 0 && (_taken_once || _pictures > 0);
            const int64_t ms = now_ms();
            if (const int width = choice.step(ms, _video->counts(), linked)) pending_width = width;
            _video->set_want_width(linked ? choice.wants_width() : 5);
            if (!linked) pending_width = 0;
            _own_kind = off == 4 ? "" : std::to_string(off), _own_mhz = tuned;
            if (const int at = tuned * 4096 + _training; at != rates_at) rates.clear(), rates_at = at;  // (another channel: built anew)
            rate_hold = rate_ask = nullptr;
            if (const int mcs = choice.mcs(); linked && mcs >= 0) {
              rate_hold = rate_bank("hold" + std::to_string(mcs));
              rate_ask = rate_bank("ask" + std::to_string(mcs));
              if (mcs != shown_mcs)
                KP_LOGI("fpvos: MCS %d asked for, %d MHz", mcs, choice.wants_width()), shown_mcs = mcs;
            }
          }
          const bool idle = !_wide && !run && !_move_mhz && said_at >= said.size() / solo::kBody;
          const auto say_made = [&](const std::string &name) {  // false: still being made, ask again
            _own_kind = off == 4 ? "" : std::to_string(off), _own_mhz = tuned;
            std::vector<uint8_t> made;
            const int state = own_command(name, &made);
            if (state == 0) return false;
            if (state == 1) {
              made.resize(std::min(made.size(), fpvos::command_reply_cap(kCommandNumbers) * solo::kBody));
              said = std::move(made), said_at = 0;
              forget_command(name);  // (said again: a new number)
              _said++;
            }
            return true;
          };
          // Link-up sequence without 0x10 (settings blob), matching tinkerglass-mod-fpvos: individual camera/encoder
          // settings are sent on demand via AirSettingsState so unknown fields on the air unit are never overwritten.
          if (up_step >= 0 && idle && next >= kVideoBy / 3 && now - up_at >= std::chrono::milliseconds(250)) {
            static constexpr const char *kUp[] = {"power", "start0", "idr1", "start0", "power"};
            std::string name = kUp[up_step];
            bool skip = false;
            if (name == "power") {
              const int mw = link_power();
              if (mw) name += std::to_string(mw);
              else skip = true;
            }
            if (skip || (!name.empty() && say_made(name))) {
              if (!skip) KP_LOGI("fpvos: link up: step %d of %zu, %s", up_step + 1, std::size(kUp), name.c_str());
              up_at = now, up_wait = now;
              if (++up_step >= int(std::size(kUp))) up_step = -1;
            }
          }
          // Linked and no picture: told to start its video again, once a second; after eight times the camera is started
          // anew by asking for the mode it has (three times at most).
          if (_pictures && now - pictured_at < std::chrono::seconds(1)) start_asks = 0, camera_asks = 0;
          else if (up_step < 0 && _taken_once && idle && next >= count && now - start_at >= std::chrono::seconds(1)) {
            if (start_asks >= 8 && camera_asks < 3) {
              ar8030::AirReport a;
              {
                std::lock_guard<std::mutex> l(_air_m);
                a = _air.air();
              }
              const uint8_t *s = a.settings;
              const std::string mode = "res" + std::to_string(s[17] | s[18] << 8) + "x" + std::to_string(s[19] | s[20] << 8) +
                                       "x" + std::to_string(s[21]);
              if (!a.have_settings || a.low_power == 1 || say_made(mode)) start_at = now, start_asks = 0, camera_asks++;
            } else if (say_made("start")) {
              start_at = now, start_asks++;
            }
          }
          // Paired on the pairing channel: once the link has held, the air unit is moved back to the channel we were on.
          if (return_to && !_wide && next >= count && now - steady_since > std::chrono::seconds(5) && _pictures &&
              now - pictured_at < kStill) {
            if (return_to != tuned && fpvos_channel(return_to)) _move_mhz = return_to;
            return_to = 0;
          }
          const bool saying = !run && said_at < said.size() / solo::kBody;
          size_t i = run ? from + kKeyRun - run : next < count ? next : top + (next - count) % (count - top);
          if (_wide && narrow) {
            if (next >= solo::kWideAsk) {  // ask for 10 MHz, again and again until the air unit's bursts move
              const size_t k = (next - solo::kWideAsk) % solo::kWideAgain;
              i = k == 0 || k == 9 ? solo::kWideAsk + (k != 0) : top + (next - solo::kWideAsk) % solo::kWidePlain;
            }
          } else if (_wide) {
            // Widened: status reports, by the cycle, as their sequence numbers go; with a picture, nothing else.
            // (The pairing's replies mixed in beside a picture dropped the link and damaged pictures.)
            i = top + k % solo::kWidePlain;
          }
          const uint8_t *body = saying ? said.data() + said_at * solo::kBody : bodies.data() + i * solo::kBody;
          if (!saying && !run && !_wide && next >= count && rate_hold) {
            const std::vector<uint8_t> *bank = rate_ask && choice.asking(now_ms()) ? rate_ask : rate_hold;
            if (bank->size() >= solo::kBody) body = bank->data() + k % (bank->size() / solo::kBody) * solo::kBody;
          }
          if (_wide && !narrow && (!_pictures || now - pictured_at > kStill)) {  // no picture: see kRateFrom
            const size_t c = k % (solo::kRateRun + solo::kRateGap);
            if (c < solo::kRateRun) body = bodies.data() + (solo::kRateFrom + c) * solo::kBody;
          }
          frame.resize(at + solo::kBody);  // (a narrow reply leaves it shorter)
          std::memcpy(frame.data() + at, body, solo::kBody);
          // bind(): the pairing, round and round, in place of the replies. Its end starts the replies from the first
          // again, which is what brings a newly paired air unit up.
          const Frames pair_set = is_binding() ? bind_set(tuned) : Frames{};
          // (only while the air unit says it is pairing; where its messages have not been read at all, at once)
          const bool bind_now = !_wide && pair_set && !pair_set->empty() && _air_pairing != 0;
          if (bind_now)
            std::memcpy(frame.data() + at, pair_set->data() + k % (pair_set->size() / solo::kBody) * solo::kBody, solo::kBody);
          else if (pairing)
            next = 0, run = 0, said.clear(), said_at = 0;
          pairing = bind_now;
          {  // narrow replies: see set_narrow(). What is said to the air unit is made wide only: it goes wide.
            const int asked = _want_narrow, set = asked == 5;
            const size_t small_body = set ? solo::kNarrowBody5 : solo::kNarrowBody;
            const Frames small_set = asked && _can_narrow ? narrow_set(tuned, set) : Frames{};
            if (saying) wide_tail = 24;
            else if (wide_tail) wide_tail--;
            const bool fresh_picture = _pictures > 0 && now - pictured_at < kNarrowStill;
            // Narrow from the first reply, the join's too, and kept, picture or none: it is for a weak link, and a change
            // costs time on air. Only what is said to the air unit goes wide, and nothing new is said without a picture.
            // Incompatible with 20/40 MHz tuning (_twenty uses a 40 MHz channel centered +10 MHz, not home channel),
            // and respect narrow_from backoff so a channel mismatch never hammers USB EP0 on every reply.
            int want = asked && !_twenty && !saying && !wide_tail && !bind_now && (_narrowed || now >= narrow_from) &&
                       small_set && small_set->size() / small_body == bodies.size() / solo::kBody ? asked : 0;
            if (want && _narrowed && want != _narrowed) want = 0;  // (from one width to the other: off first)
            if (_want_narrow && !_narrowed && !want && now >= narrow_said + std::chrono::seconds(5)) {
              narrow_said = now;
              KP_LOGI("fpvos: replies stay wide: picture %lld ms old, reply %zu of %zu, saying %d, pairing %d, width %d, "
                      "held %lld ms", (long long)std::chrono::duration_cast<std::chrono::milliseconds>(now - pictured_at).count(),
                      size_t(next), size_t(count), int(saying), int(bind_now), int(_wide),
                      (long long)std::chrono::duration_cast<std::chrono::milliseconds>(narrow_from - now).count());
            }
            // Said to the adapter's program in one register (0x708, which else only says "stop"): it works out the rest
            // itself. Said again twice a second: what is in that register does not always stay.
            if (want != _narrowed || (narrow_words && now - word_at >= std::chrono::milliseconds(500))) {
              try {
                if (want && !_narrowed) {
                  const uint32_t rf = r.r32(0x2800 + 0x18 * 4) & 0xfffffu;
                  const int home = _wide ? solo::kWideChannel : solo::wifi_channel(tuned);
                  if (int(rf & 0xff) != home) {
                    KP_LOGW("fpvos: replies stay wide: the adapter reads channel %u (%d wanted)", rf & 0xff,
                            home);
                    want = false, narrow_from = now + kSteady;
                  }
                }
                {  // (a "stop" written over this is written again at the next bank)
                  r.w32(0x0708, 0xfe000000u | (++narrow_words & 0xffffu) << 8 | uint32_t(want != 0) | (_wide ? 2u : 0u) | (want == 5 ? 4u : 0u));  // (bit 1: one channel down)
                  word_at = now;
                  if (want != _narrowed) {
                    _narrowed = want;
                    KP_LOGI("fpvos: replies now %s%s", want == 5 ? "narrow (5 MHz)" : want ? "narrow (10 MHz)" : "wide",
                            !want && !fresh_picture ? ": the picture stopped" : "");
                  }
                }
              } catch (const std::exception &e) {  // (a refused register read or write: the next reply tries again)
                KP_LOGW("fpvos: replies: switching failed, to be tried again: %s", e.what());
              }
              want = _narrowed;
            }
            if (want) {
              frame.resize(at + small_body);
              // (the same reply as `body`: a 10 MHz link puts others than the i-th in while there is no picture)
              std::memcpy(frame.data() + at, small_set->data() + size_t(body - bodies.data()) / solo::kBody * small_body, small_body);
            }
          }
          const auto sending = std::chrono::steady_clock::now();
          const bool sent = s.radio()->send_packet(frame.data(), frame.size());
          perf::add(perf::kSend, uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - sending).count()));
          sends++;
          const int took = int(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - sending).count());
          if (took > worst_send) worst_send = took;
          if (took > 2000) slow_sends++;
          if (sent) next += !bind_now && !run, _replies++, said_at += saying && !bind_now, refused = 0;
          else refused++;
          if (run) run--;
        }
        } catch (const std::exception &e) {  // (the run ends, and the next puts things in order)
          KP_LOGW("fpvos: replies: %s", e.what());
          refused = 3;
        }
      });
      // However this run is left, an error thrown on a failing adapter included, the sender is stopped and waited for:
      // a thread still running when its handle goes ends the app.
      struct Joined {
        std::function<void()> join;
        ~Joined() { join(); }
      } const sender_joined{[&] {
        if (!sender.joinable()) return;
        stop = true;
        try {  // (lets go of the held replies, so that the sender can end; fails where the adapter is gone)
          r.w8(0x0522, 0);
        } catch (const std::exception &) {
        }
        sender.join();
      }};

      std::deque<std::array<float, solo::kPerBank>> kept;  // each bank's powers
      std::deque<uint32_t> kept_seqs;
      std::vector<WifiVideo::cf> a, b;  // the two antennas
      uint32_t expected = 0, look_at = 0, armed = 0;
      std::atomic<uint32_t> stop_at{kRun}, heard_seq{0};
      std::future<solo::Rhythm> look;
      solo::Rhythm seen;  // the last look that found the air unit
      double was_out = 0;  // (10 MHz: the last look's distance from the plan)
      bool have_was_out = false;
      bool have_arm = false, gone = false, retime = false;
      // A run's stream is clean or damaged from its start to its end (MEASURED on the S25 Ultra: 3..11 banks a 10 s
      // flagged, or 400..540, never between). Lost banks are counted by the second; two seconds in a row with over a
      // third gone, after the first kSettle banks, ends the run, and the next one is mostly clean. Not more than
      // kDirtyMax runs one after the other, so that a bad day cannot keep it from ever settling.
      bool dirty = false;
      uint32_t win_lost = 0, win_n = 0;
      int bad_secs = 0;
      // Where in the air unit's cycle the banks are lost, and where the signal is (28 slices of it, from the bank
      // count: only their relation to one another matters). Logged every 5 s.
      constexpr int kSlices = 28;
      std::array<double, kSlices> ph_en{};
      std::array<uint32_t, kSlices> ph_n{}, ph_lost{};
      uint32_t ph_banks = 0;
      std::array<bool, kSlices> ph_quiet{};  // (slices where over half the banks were lost in the last 5 s: our reply's)
      bool ph_known = false;
      double peak_bank_e = 0;
      int burst_loss_logged = 0;
      int unseen = 0;
      double cycle = period;  // the air unit's, as followed
      const auto slice_of = [&](uint32_t q) { return int(std::fmod(q * bank_us / cycle, 1.0) * kSlices) % kSlices; };
      c.la.igi = _igi;
      c.rxdma_pulse_us = _unwedge_us;
      c.depth = 768;  // 60 ms of reads posted, as the analog watch has at 40 MS/s
      if (const char *e = std::getenv("FPVOS_DEPTH")) c.depth = std::min(1024, std::max(16, std::atoi(e)));  // (a test)
      Stream8822b stream(s, c);
      StreamStats st;
      std::vector<int16_t> one;
      // As the analog receiver does: the thread that reads the adapter only copies each bank, and another works on it.
      // The reading thread must never wait, or the adapter's stream falls out of step.
      constexpr size_t kBank = 8192 * 8;
      const size_t kBacklog = 400u * rate_scale;
      std::mutex qm;
      std::condition_variable qcv;
      std::deque<std::pair<std::vector<uint8_t>, uint32_t>> queued;
      std::vector<std::vector<uint8_t>> spare;
      bool run_over = false;
      std::string broke;
      size_t most_waiting = 0;
      // (for the log) Our own replies, as they go on air: the receiver holds one value while the adapter sends.
      uint64_t held_word = 0, held_for = 0, last_on_air = 0;
      unsigned on_air = 0, off_time = 0;
      double apart = 0;
      const auto process = [&](const uint8_t *bank, uint32_t seq) {
        // (a study, FPVOS_HAMMER=1: the chip's clock read at every bank, to count the reads it refuses)
        static const bool hammer = std::getenv("FPVOS_HAMMER") != nullptr;
        if (hammer) {
          static uint64_t reads = 0;
          (void)solo::read_again(r, 0x0568);
          if (++reads % 20000 == 0) KP_LOGW("fpvos: HAMMER %llu clock reads so far", (unsigned long long)reads);
        }
        if (!have_arm) armed = r.r32(0x0700), have_arm = true;
        one.clear(), keep(one, bank), _banks++;
        {
          double e = 0;
          for (size_t i = 0; i < one.size(); i += 16) e += std::abs(int(one[i]));
          const double avg_e = e / (one.size() / 16);
          if (avg_e > peak_bank_e) peak_bank_e = avg_e;
          const int sl = slice_of(seq);
          ph_en[sl] += avg_e, ph_n[sl]++;
        }
        if (_wide) {
          const int is = meter.add(one.data());
          if (is != width.load()) KP_LOGI("fpvos: the air unit's signal is %d MHz wide", is);
          width = is;
        }
        {
          const uint32_t gap = seq > expected ? seq - expected : 0;
          for (uint32_t q = expected; q < seq && seq - expected < 4096; q++) {
            ph_lost[slice_of(q)]++;
            if (ph_known && !ph_quiet[slice_of(q)] && burst_loss_logged++ < 400)  // (a study, with WSDR_DROPLOG: why)
              KP_LOGI("fpvos: BURSTLOSS %u slice %d", q, slice_of(q));
          }
          if (++ph_banks >= 5 * kLook) {
            std::string en, lo;
            for (int i = 0; i < kSlices; i++)
              en += " " + std::to_string(ph_n[i] ? int(ph_en[i] / ph_n[i]) : 0), lo += " " + std::to_string(ph_lost[i]);
            KP_LOGI("fpvos phase (28 slices of the cycle): signal%s | banks lost%s", en.c_str(), lo.c_str());
            for (int i = 0; i < kSlices; i++) ph_quiet[i] = ph_lost[i] > ph_n[i];
            ph_known = true;
            ph_en.fill(0), ph_n.fill(0), ph_lost.fill(0), ph_banks = 0;
          }
          win_lost += gap, win_n += 1 + gap;
          if (win_n >= kLook) {
            const bool bad = win_lost * 3 > win_n;
            bad_secs = bad ? bad_secs + 1 : 0;
            if (bad_secs >= 2 && seq > kSettle && _dirty_runs < kDirtyMax && !dirty) {
              dirty = true;
              // (a restart was tried: all four came up as damaged as the run before. Logged only.)
              KP_LOGW("fpvos: the stream is damaged (%u of %u banks lost in the last second): run %d of at most %d, seen only",
                      win_lost, win_n, _dirty_runs + 1, kDirtyMax);
            }
            win_lost = win_n = 0;
          }
        }
        for (; expected < seq && expected < stop_at; expected++)  // (a lost bank)
          a.insert(a.end(), 8192, 0.f), b.insert(b.end(), 8192, 0.f);
        expected = seq + 1;
        const uint64_t *w = reinterpret_cast<const uint64_t *>(bank);  // path B: 24 bits up in the same words
        if (!_wide)
          for (int i = 0; i < 8192; i++) {
            if (w[i] != held_word) {
              held_word = w[i], held_for = 0;
              continue;
            }
            if (++held_for != (_forty ? 40000u : 20000u)) continue;  // (a millisecond of one value: a reply of 1.75 ms)
            const uint64_t at_sample = uint64_t(seq) * 8192 + i;
            if (last_on_air) {
              apart = double(at_sample - last_on_air) / (_forty ? 40.0 : 20.0);
              const double n = std::max(1.0, std::round(apart / cycle));
              if (std::fabs(apart - n * cycle) > 60 * n) off_time++;  // (for the log)
            }
            last_on_air = at_sample, on_air++;
          }
        for (int i = 0; i < 8192; i++) {
          a.emplace_back(float(16 * one[2 * i]), float(16 * one[2 * i + 1]));
          b.emplace_back(float(16 * la_i(w[i] >> 24)), float(16 * la_q(w[i] >> 24)));
        }
        if (a.size() >= kFed * 8192)
        {
          _video->samples(a.data(), b.data(), a.size(),
                          _wide ? solo::kWideCentre : (kFpvosHome - off + 5 * solo::channel_add() + (_twenty ? 10 : 0)) * 1e6,
                          _forty ? 40e6 : 20e6);
          a.clear(), b.clear();
        }
        kept.emplace_back(), solo::powers(one.data(), kept.back().data()), kept_seqs.push_back(seq);
        if (kept.size() > kKept) kept.pop_front(), kept_seqs.pop_front();
        if (!running && ended != std::chrono::steady_clock::time_point{})
          _restart_ms = int(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - ended).count());
        running = true;

        // where the air unit's bursts are now, beside where the releases are planned for
        if (look.valid() && look.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
          const solo::Rhythm found = look.get();
          if (found.found < 20) {
            if (++unseen >= kUnheard && !_anyway) gone = true;
          } else if (stop_at == kRun) {
            unseen = 0, seen = found;
            // (the chip's clock, for the look's timing. If the adapter refuses it five times, this look is let go: the
            // next comes in a second, and a run is not ended for the timing of one)
            uint32_t chip = 0;
            bool got_chip = true;
            try {
              chip = solo::read_again(r, 0x0568) - r0;
              if (std::getenv("FPVOS_NB")) {  // (the test: is the clock still narrow while the stream runs? Every tenth look)
                static unsigned looks;
                if (looks++ % 10 == 0) KP_LOGI("fpvos: streaming with 0x8ac %08x", solo::read_again(r, 0x08ac));
              }
            } catch (const std::exception &e) {
              got_chip = false;
              KP_LOGW("fpvos: the chip's clock could not be read for this look (%s): skipped", e.what());
            }
            if (got_chip) {
            const auto now = std::chrono::steady_clock::now();
            std::lock_guard<std::mutex> l(pm);
            const double out = std::remainder(double(int32_t(armed - r0)) + found.at + solo::kReleaseUs - origin, step);
            _drift_us = int(std::lround(out));
            if (_wide || _twenty) {  // (20 MHz too: the same step)
              // (A change of width moves the air unit's bursts 140 us. The program was once told to move with it, by
              // REG 0x708; on a phone that writes its own things there, the program took those for its cycle, and no
              // reply was in time again. So it keeps to its plan, and a move is a new run with a new plan, which
              // takes under half a second.)
              // A change of width is a jump from the last look; the clocks' slow drift is not one, and is put right
              // another way. (Which width it now is, the signal itself says: WidthMeter.)
              const double jump = have_was_out ? (out - was_out) : 0.0;
              was_out = out;
              have_was_out = true;
              const double max_jump = _forty ? 1600.0 : 600.0;
              if (std::fabs(jump) > 100 && std::fabs(jump) < max_jump && !_anyway) {
                retime = true;
              } else if (std::fabs(out) > 200 && !_anyway) {  // (as at 5 MHz: 100 ended a run about every 50 s)
                // (drift: a new plan, with the cycle that would have fitted)
                const double fitted = step + out / std::max(1.0, std::floor((double(chip) - origin) / step));
                cycle = std::clamp(fitted, 5630.0, 5638.0);
                retime = true;
              }
              _period_ns = int(std::lround(cycle * 1000));
              zero = now - host(chip);
            } else if (std::fabs(out) > 350 && !_anyway) {
              gone = true;  // (moved too far to follow: begin again)
            } else {
              // (the program keeps to its plan: drifted, it is given a new one, with the cycle that would have fitted)
              if (std::fabs(out) > 200 && !_anyway)
                cycle = step + out / std::max(1.0, std::floor((double(chip) - origin) / step)), retime = true;
              _period_ns = int(std::lround(cycle * 1000));
              // (the phone's clock and the adapter's go their own ways: by the phone's alone, the replies were handed
              // over faster than they were let go, until the adapter would take no more)
              zero = now - host(chip);
            }
            }
          }
        }
        if (!look.valid() && seq >= look_at && kept.size() >= kKept) {
          // If no burst has been decoded for >300 ms, check raw bank amplitude to tell clipping apart from a fade:
          // high raw amplitude (>600) means ADC saturation -> raise IGI; low (<100) means fade -> lower IGI.
          const int64_t hm = _heard_ms.load();
          if (hm && now_ms() - hm > 300) {
            if (peak_bank_e > 600.0 && _igi.load() < 0x68)
              _igi = std::min(_igi.load() + 8, 0x68);
            else if (peak_bank_e < 100.0 && _igi.load() > 0x20)
              _igi = std::max(_igi.load() - 6, 0x20);
          }
          peak_bank_e = 0;
          // (10 MHz: the air unit's bursts move 140 us at each change of width, and it gives the link up after
          // about a second without a reply in time: looked at five times a second, over fewer banks)
          look_at = seq + (_wide || _twenty ? kLook / 5 : kLook);
          const size_t over = _wide || _twenty ? kKept / 2 : kKept;
          look = std::async(std::launch::async,
                            [banks = std::vector<std::array<float, solo::kPerBank>>(kept.end() - over, kept.end()),
                             seqs = std::vector<uint32_t>(kept_seqs.end() - over, kept_seqs.end()), bank_us] {
                              std::vector<float> p;
                              p.reserve(banks.size() * solo::kPerBank);
                              for (const auto &v : banks) p.insert(p.end(), v.begin(), v.end());
                              return solo::rhythm(p, seqs, bank_us);
                            });
        }

        // to end: the app is closing, the air unit has gone, another channel was picked, or the adapter has stopped
        // taking frames (its transmit memory wants putting in order)
        const int wanted = _want_mhz.load();
        if (stop_at == kRun && (_quit || gone || retime || refused >= 3 || (fpvos_channel(wanted) && wanted != tuned)))
          ending = true, stop_at = std::min(heard_seq + kStopIn, kRun - 1);
        // (said at every bank until it has stopped: what is in that register does not always stay)
        if (stop_at != kRun) r.w32(0x0708, 0xff000000u | stop_at.load());
      };
      std::thread processor([&] {
        for (;;) {
          std::pair<std::vector<uint8_t>, uint32_t> next_bank;
          {
            std::unique_lock<std::mutex> l(qm);
            qcv.wait(l, [&] { return run_over || !queued.empty(); });
            if (queued.empty()) return;
            next_bank = std::move(queued.front()), queued.pop_front();
          }
          try {
            if (broke.empty()) {
              perf::Scope timed(perf::kUsbBank);
              process(next_bank.first.data(), next_bank.second);
            }
          } catch (const std::exception &e) {
            broke = e.what(), stop_at = 0;
            KP_LOGW("fpvos: a bank could not be processed (%s): the run is ended", e.what());
          }
          std::lock_guard<std::mutex> l(qm);
          spare.push_back(std::move(next_bank.first));
        }
      });
      const auto finish = [&] {
        {
          std::lock_guard<std::mutex> l(qm);
          run_over = true;
        }
        qcv.notify_all();
        processor.join();
      };
      try {
        st = stream.run([&](const uint8_t *bank, const BankInfo &bi) {
          std::vector<uint8_t> v;
          {
            std::lock_guard<std::mutex> l(qm);
            if (!spare.empty()) v = std::move(spare.back()), spare.pop_back();
          }
          v.assign(bank, bank + kBank);
          heard_seq = bi.seq;
          {
            std::lock_guard<std::mutex> l(qm);
            if (queued.size() >= kBacklog) spare.push_back(std::move(queued.front().first)), queued.pop_front();
            queued.emplace_back(std::move(v), bi.seq);
            most_waiting = std::max(most_waiting, queued.size());
          }
          qcv.notify_one();
          return bi.seq + 1 < stop_at;
        });
        finish();
        c.depth = 256;
        if (!broke.empty()) throw std::runtime_error(broke);
      } catch (...) {
        if (processor.joinable()) finish();
        stop = true;
        try {  // (fails where the adapter is gone: the sender must be waited for either way, or the app dies)
          r.w8(0x0522, 0);
        } catch (const std::exception &) {
        }
        sender.join();
        throw;
      }
      stop = true;
      ended = std::chrono::steady_clock::now(), _restarts++;
      if (dirty) _dirty_runs++;
      else if (expected > 20 * kLook) _dirty_runs = 0;  // (a run that lasted: the next one may be put right again)
      KP_LOGI("fpvos: why the run ended: quit %d, gone %d (unseen %d), retime %d, refused %d, channel change %d, bank error \"%s\", stream error \"%s\", expected %u of %u",
              int(_quit.load()), int(gone), int(unseen), int(retime), int(refused.load()), int(fpvos_channel(_want_mhz.load()) && _want_mhz.load() != tuned),
              broke.c_str(), st.error.c_str(), unsigned(expected), unsigned(kRun));
      const uint32_t arm_before = arm;  // (air.at is from there)
      cpu.dmem_read(0xA110, &arm, 4);
      // why: a break in the picture starts here
      const int asked_for = _want_mhz.load();
      KP_LOGI("fpvos: run ended after %.1f s (%s%s%s%s), timing %d us out, cycle %.3f us, replies late by up to %d us, "
              "%d over 2 ms, slowest send %d us",
              expected * bank_us * 1e-6, gone ? (unseen >= kUnheard ? "air unit not heard" : "its timing jumped") : "",
              refused >= 3 ? "adapter refused replies" : "",
              fpvos_channel(asked_for) && asked_for != tuned ? "channel changed" : "",
              retime ? "timed again" : dirty ? "damaged stream" : !gone && refused < 3 && !_quit && expected >= kRun ? "end of run" : "", _drift_us.load(), cycle,
              worst_late.load(), very_late.load(), worst_send.load());
      KP_LOGI("fpvos: replies %d (%d over 2 ms to send), banks waiting %zu; on air %u, %u off their time, last %.0f us apart; "
              "adapter's power step %d (sent at 40 at least)",
              sends.load(), slow_sends.load(), most_waiting, on_air, off_time, apart, _calibrated.load());
      {  // (the guest's own timing, now that it has stopped: reading it while replies are queued writes over them)
        uint32_t g[7] = {};
        cpu.dmem_read(0xA010, g, sizeof g);
        KP_LOGI("fpvos: the adapter's program: period %u us and %u/256 (given %u us)", g[2], g[5], whole);
      }
      cpu.dmem_write(0xA010, none, sizeof none);
      r.w8(0x0522, 0);  // let go of what is left, so the sender can end
      sender.join();
      const bool stuck = refused >= 3 && st.error.empty();  // (a stream that stopped lets no reply out either)
      if (refused >= 3 && !st.error.empty()) {
        if (++refused_runs >= 2 || !solo::frames_in_lower_half(r)) throw std::runtime_error("the adapter is stuck");
      } else if (stuck) {
        KP_LOGW("fpvos: the adapter stopped taking replies");
        if (++refused_runs >= 2 || !solo::frames_in_lower_half(r)) throw std::runtime_error("the adapter is stuck");
      } else {
        refused_runs = 0;
      }
      r.w8(0x0522, 0xff);
      if (!st.error.empty()) {  // joined again in place; opened again only if it goes on
        KP_LOGW("fpvos: stream error: %s", st.error.c_str());
        // Only treat 0xFF08 port_reset as fatal when a stream error actually occurred — never on a clean retime!
        if (s.port_reset()) {
          KP_LOGW("fpvos: USB port reset during stream error: reopening adapter immediately");
          throw std::runtime_error("USB port reset");
        }
        if (++stream_errors >= 4) {
          fall_back_to_slow_wedge();
          throw std::runtime_error(st.error);
        }
        gone = true;
      } else {
        stream_errors = 0;
      }

      margin = 40000;
      const int now_wanted = _want_mhz.load();
      if (fpvos_channel(now_wanted) && now_wanted != tuned) air.found = 0, fresh = true;  // another channel was picked
      else if (_anyway) air.found = 20, air.at = 0;
      else if (unseen >= kUnheard) air.found = 0, fresh = true;  // gone: wait for it, and join from the start
      else if (!seen.found) air.at += double(int32_t(arm_before - arm));  // (not heard in this run: the rhythm as it was)
      else air = seen, period = cycle, learned = retime ? cycle : learned;
    }
    r.w8(0x0522, 0);
  }

  // The next thing the air unit's reports say it has not taken, by the name of its replies' file, or empty.
  std::string unsaid(std::chrono::steady_clock::time_point now, bool linked) {
    ar8030::AirReport a;
    {
      std::lock_guard<std::mutex> l(_air_m);
      a = _air.air();
    }
    const int64_t t_ms = now_ms();
    if (!linked) {
      int dummy = 0;
      _air_power.step(_set_power, _set_standby, a, false, t_ms, dummy);
      std::array<int32_t, fpvos::kAirSetCount> want;
      {
        std::lock_guard<std::mutex> l(_air_set_m);
        want = _air_want;
      }
      _air_settings.step(want, a, _link.air, false, false);
      return {};
    }
    if (_said && now - _told < std::chrono::seconds(1)) return {};
    if (!a.count) return {};

    // 1. Re-send video mode after Rotate (camera restarts rotated only when mode is sent anew).
    if (_re_send_mode) {
      std::string mode;
      {
        std::lock_guard<std::mutex> l(_mode_m);
        mode = _mode;
      }
      if (mode.empty() && a.have_settings) {
        const uint8_t *s = a.settings;
        const unsigned w = unsigned(s[17] | s[18] << 8), h = unsigned(s[19] | s[20] << 8), fps = s[21];
        if (w && h && fps) mode = std::to_string(w) + "x" + std::to_string(h) + "x" + std::to_string(fps);
      }
      if (mode.empty()) mode = "1920x1080x60";
      const std::string nm = "res" + mode;
      if (own_command(nm, nullptr) == 0) return {};
      _re_send_mode = false, _told = now;
      KP_LOGI("fpvos: video mode %s re-sent after rotate", mode.c_str());
      return nm;
    }

    // 2. Strips (when air unit reports strips_most > 0).
    const int strips = std::min(int(_set_strips), a.strips_most), coming = _strips_seen ? int(_strips_seen) : a.strips;
    if (strips != _strips_asked || coming == strips) _strips_asked = strips, _strips_next = {}, _strips_gap = 3;
    if (strips > 0 && coming != strips && now >= _strips_next) {
      const std::string nm = "strips" + std::to_string(strips);
      if (own_command(nm, nullptr) == 0) return {};
      _told = now, _strips_next = now + std::chrono::seconds(_strips_gap), _strips_gap = std::min(2 * _strips_gap, 16);
      KP_LOGI("fpvos: %d strips asked (%d come now; the air unit says %d of %d)", strips, coming, a.strips, a.strips_most);
      return nm;
    }

    // 3. Air unit power & standby (fitted to model/capabilities; standby compared against Type 4 low_setting).
    int send_power = 0;
    const int ask_pwr = _air_power.step(_set_power, _set_standby, a, true, t_ms, send_power);
    if (ask_pwr & fpvos::AirPowerControl::kAskLow) {
      if (ask_pwr & fpvos::AirPowerControl::kAskPower) _air_power.power_tries--;  // defer power to next tick without burning a retry
      const std::string nm = "standby" + std::to_string(_set_standby.load());
      if (own_command(nm, nullptr) == 0) {
        _air_power.low_tries--;  // not built yet: retry next tick
        return {};
      }
      _told = now;
      return nm;
    }
    if ((ask_pwr & fpvos::AirPowerControl::kAskPower) && send_power > 0) {
      const std::string nm = "power" + std::to_string(send_power);
      if (own_command(nm, nullptr) == 0) {
        _air_power.power_tries--;
        return {};
      }
      _told = now;
      return nm;
    }

    // 4. Explicit video mode change.
    {
      std::lock_guard<std::mutex> l(_mode_m);
      if (!_mode.empty() && _mode_tries < 3) {
        const std::string nm = "res" + _mode;
        if (own_command(nm, nullptr) == 0) return {};
        _mode_tries++, _told = now;
        KP_LOGI("fpvos: video mode %s asked", _mode.c_str());
        return nm;
      }
    }

    // 5. Camera & encoder settings (AirSettingsState: capability-gated, once per air unit / boot run).
    std::array<int32_t, fpvos::kAirSetCount> want;
    {
      std::lock_guard<std::mutex> l(_air_set_m);
      want = _air_want;
    }
    const bool armed = a.low_setting == 1 && a.low_power == 0;
    const int id = _air_settings.step(want, a, _link.air, true, armed);
    if (id >= 0) {
      const std::string nm = fpvos::air_set_command(id, want[size_t(id)]);
      if (nm.empty()) return {};
      if (own_command(nm, nullptr) == 0) {
        _air_settings.sent[size_t(id)] = fpvos::kAirSetUnset;  // still building: try again
        return {};
      }
      _told = now;
      if (id == fpvos::kSetRotate) _re_send_mode = true;
      KP_LOGI("fpvos: air setting %s queued", nm.c_str());
      return nm;
    }
    return {};
  }

  // ---- the replies, all built here (own_id.h): nothing is recorded ----
  // A set of frames, or null while it is being made (ask again), or empty where it cannot be made.
  using Frames = std::shared_ptr<const std::vector<uint8_t>>;

  kp::reply::Identity ground() const {  // the receiver the replies name
    return {uint8_t(_own_id >> 24), uint8_t(_own_id >> 16), uint8_t(_own_id >> 8), uint8_t(_own_id)};
  }
  static double frame_off(int off_mhz) { return -(off_mhz + 6) * 1e6; }  // (FrameMaker's: -10e6 at the 4 MHz offset)
  kp::reply::Tables tables(int training) const {
    kp::reply::Tables t;
    t.training = training;
    // At 20 MHz FPVOS_TOP=8 asks for MCS 8 (a test: its 20 MHz layout is computed, never read off the air yet).
    const char *top = std::getenv("FPVOS_TOP");
    t.ask_mcs = _twenty && top ? std::atoi(top) : -1;
    return t;
  }
  void wait_built() {  // the builders write into this object
    while (_builders) std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  // The set `name` of `size` bytes: from memory, else from its file in _dir, else made by `make` on a thread of its own.
  // (one at a time: the picture is received meanwhile. `slow`: the narrow ones, minutes; they have a turn of their own,
  // so that no channel's ordinary replies wait for them.)
  Frames made_set(const std::string &name, size_t size, std::function<bool(std::vector<uint8_t> &)> make, bool slow = false) {
    std::lock_guard<std::mutex> l(_own_m);
    const auto have = _sets.find(name);
    if (have != _sets.end()) return have->second;
    bool &making = slow ? _making_slow : _making;
    if (making) return {};
    making = true, _builders++;
    std::thread([this, name, size, make = std::move(make), file = _dir + "made-" + name, &making, slow] {
      auto frames = std::make_shared<std::vector<uint8_t>>();
      try {
        *frames = solo::load(file, size + 1);
        if (frames->size() != size) {
          const auto t0 = std::chrono::steady_clock::now();
          if (!make(*frames) || frames->size() != size) {
            frames->clear();
            // (no name in the log: it holds the receiver ID)
            if (!_quit) KP_LOGW("fpvos: the %s replies cannot be built", name.substr(0, name.find('.')).c_str());
          } else {
            FILE *f = std::fopen(file.c_str(), "wb");
            const bool ok = f && std::fwrite(frames->data(), 1, size, f) == size;
            if (f) std::fclose(f);
            if (!ok) std::remove(file.c_str());
            KP_LOGI("fpvos: %zu bytes of replies built in %.1f s", size,
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
          }
        }
      } catch (const std::exception &e) {
        frames->clear();
        KP_LOGW("fpvos: the replies could not be built (%s)", e.what());
      }
      {
        std::lock_guard<std::mutex> g(_own_m);
        if (_sets.size() >= kSetsKept) _sets.clear();  // (those in use are held by their users)
        if (!slow || !frames->empty()) _sets[name] = std::move(frames);  // (a stopped one is made another time)
        making = false;
      }
      _builders--;  // (last: the object may go now)
    }).detach();
    return {};
  }
  std::string set_name(const char *kind, int mhz, int training) const {
    const kp::reply::Tables t = tables(training);
    char out[80];
    std::snprintf(out, sizeof out, "%s.%08x.%d.%d.%d", kind, unsigned(_own_id), mhz, training, t.ask_mcs);
    return out;
  }
  // The link's replies for `mhz`: the join, or on a 10 MHz link the set described at kWideChannel.
  Frames join_set(int mhz) {
    const int training = _training;
    if (training < 0) return {};
    const bool wide = _wide;
    const double off = wide ? 0 : frame_off(solo::offset_of(mhz));
    return made_set(set_name(wide ? "wide" : "join", mhz, training), (wide ? solo::kWideSet : solo::kJoin) * solo::kBody,
                    [t = tables(training), who = ground(), mhz, off, wide](std::vector<uint8_t> &out) {
                      std::vector<uint8_t> join;
                      if (!kp::reply::put_join(t, who, mhz, off, solo::kBody, join)) return false;
                      if (!wide) return out.swap(join), true;
                      std::vector<uint8_t> plain, fast, ask[2];
                      const kp::header::Control six = kp::header::rate(6, true);
                      // (the radio's width gear 3 is 10 MHz: said to the camera app and to the radio)
                      if (!kp::reply::put_plain(t, who, mhz, off, solo::kBody, plain) ||
                          !kp::reply::put_plain(t, who, mhz, off, solo::kBody, fast, &six) ||
                          !kp::reply::put_command(t, who, mhz, off, solo::kBody, kp::packet::kAppPort,
                                                  kp::reply::air_message(16, 0x24, {3}), 16, 1, ask[0]) ||
                          !kp::reply::put_command(t, who, mhz, off, solo::kBody, kp::packet::kRadioPort,
                                                  kp::packet::radio_width(10), 17, 1, ask[1]))
                        return false;
                      join.resize(solo::kWideAsk * solo::kBody);
                      std::memcpy(&join[solo::kRateFrom * solo::kBody], fast.data(), solo::kRateRun * solo::kBody);
                      out = std::move(join);
                      for (const auto &a : ask) out.insert(out.end(), a.begin(), a.end());
                      const size_t places = plain.size() / solo::kBody;
                      for (size_t i = 0; i < solo::kWideAfter; i++) {
                        const auto from = plain.begin() + long(i % places * solo::kBody);
                        out.insert(out.end(), from, from + long(solo::kBody));
                      }
                      return true;
                    });
  }
  Frames bind_set(int mhz) {
    const int training = _training;
    if (training < 0 || _wide) return {};
    const double off = frame_off(solo::offset_of(mhz));
    return made_set(set_name("bind", mhz, training), solo::kBindSet * solo::kBody,
                    [t = tables(training), who = ground(), mhz, off](std::vector<uint8_t> &out) {
                      return kp::reply::put_bind(t, who, mhz, off, solo::kBody, out);
                    });
  }
  // join_set(mhz), each frame made narrow: 10 MHz (five: false) or 5.
  Frames narrow_set(int mhz, bool five) {
    const Frames wide_frames = join_set(mhz);
    if (!wide_frames || wide_frames->empty()) return {};
    const bool wide = _wide;
    const int off_mhz = wide ? -6 : solo::offset_of(mhz);
    const size_t body = five ? solo::kNarrowBody5 : solo::kNarrowBody;
    const std::string name = set_name(wide ? "wide" : "join", mhz, _training) + (five ? ".n5" : ".n10");
    return made_set(name, wide_frames->size() / solo::kBody * body,
                    [this, wide_frames, off_mhz, body, five](std::vector<uint8_t> &out) {
                      const kp::reply::NarrowMaker maker(kp::reply::kBandLow, kp::reply::kBandHigh, frame_off(off_mhz),
                                                         five ? 5e6 : 10e6, off_mhz < 0 ? -5e6 : 5e6);
                      std::map<std::string, std::vector<uint8_t>> done;  // (a set repeats its frames)
                      out.clear();
                      for (size_t i = 0; i < wide_frames->size(); i += solo::kBody) {
                        std::vector<uint8_t> &small = done[std::string(wide_frames->begin() + long(i), wide_frames->begin() + long(i + solo::kBody))];
                        if (_quit) return false;
                        if (small.empty()) small = maker.make(wide_frames->data() + i, solo::kBody);
                        if (small.size() != body) return false;
                        out.insert(out.end(), small.begin(), small.end());
                      }
                      return true;
                    }, true);
  }

  // The power said at a link-up: the one chosen here (clamped to the air unit's model/capabilities), else what the air
  // unit says it is set to. 0: not known.
  int link_power_of(const ar8030::AirReport &r) const {
    const int mw = _set_power > 0 ? _set_power.load() : r.power;
    if (mw <= 0) return 0;
    return fpvos::air_power_clamp(mw, r.model, r.fine_power, (r.has & ar8030::kAirPwr400) != 0);
  }
  int link_power() {
    std::lock_guard<std::mutex> l(_air_m);
    return link_power_of(_air.air());
  }
  // 1: ready (copied to *out if asked); 0: being made, ask again; -1: cannot be made
  // slot: for a command kept in several copies, each with a number of its own (keyframe_slot), else -1.
  int own_command(const std::string &name, std::vector<uint8_t> *out, int slot = -1) {
    const int training = _training;
    if (training < 0) return -1;  // (no air unit heard yet)
    const double off_hz = frame_off(_own_kind == "10" ? -6 : _own_kind.empty() ? 4 : std::atoi(_own_kind.c_str()));
    const int mhz = _own_mhz;
    const std::string key = slot < 0 ? own_key(name) : own_key(name) + "#" + std::to_string(slot);
    kp::reply::Command what;  // (fpvos/commands.h)
    // "ask6", "hold6": the plain replies with MCS 6 asked for, or confirmed, in their headers (switching.h)
    const bool ask = name.rfind("ask", 0) == 0, rate = ask || name.rfind("hold", 0) == 0;
    const int mcs = rate ? std::atoi(name.c_str() + (ask ? 3 : 4)) : -1;
    const bool radio = name.rfind("radio", 0) == 0;  // (the radio's own request: not one of the camera's commands)
    if (name == "start") what = {0x28, {1}};  // (start video: said by run() itself, so not among commands.h's by name)
    else if (name == "start0") what = {0x28, {0}};  // (as the link-up sequence says it)
    else if (name == "settings") {
      std::lock_guard<std::mutex> l(_air_m);
      if (!_air.air().have_settings) return -1;
      const auto t = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch());
      what = kp::reply::settings_command(_air.air().settings, uint32_t(t.count() / 1000000), uint32_t(t.count() % 1000000),
                                         link_power_of(_air.air()));
    } else if (!radio && !rate && !kp::reply::command_of(name, what)) return -1;
    const int command = what.code;
    std::lock_guard<std::mutex> l(_own_m);
    const auto done = _own_done.find(key);
    if (done != _own_done.end()) {
      if (done->second.empty()) return -1;  // (failed)
      if (out) *out = done->second;
      return 1;
    }
    if (_own_busy.count(key)) return 0;
    _own_busy.insert(key);
    _builders++;
    const int air_seq = rate ? 0 : 16 + int(_own_seq++ % 224);  // (the air unit ignores a number it has seen: "frame 2 again")
    if (!rate) KP_LOGI("fpvos: command %s has number %d", name.c_str(), air_seq);
    const size_t from = size_t(air_seq) % kp::reply::kPlaces;
    std::thread([this, name, key, off_hz, mhz, command, payload = what.payload, air_seq, radio, rate, ask, mcs, from, who = ground(), t = tables(training)] {
      const auto t0 = std::chrono::steady_clock::now();
      std::vector<uint8_t> all;
      try {
        if (rate) {
          const kp::header::Control control = kp::header::rate(mcs, ask);
          if (!kp::reply::put_plain(t, who, mhz, off_hz, solo::kBody, all, &control))
            KP_LOGW("fpvos: the replies for MCS %d cannot be built", mcs);
        } else {
        // (radio5, radio20: what the goggles ask the air unit's radio for that width with; the rest are the camera app's)
        const std::vector<uint8_t> message = radio ? kp::packet::radio_width(std::atoi(name.c_str() + 5)) : kp::reply::air_message(air_seq, command, payload);
        std::vector<uint8_t> few;
        if (kp::reply::put_command(t, who, mhz, off_hz, solo::kBody, radio ? kp::packet::kRadioPort : kp::packet::kAppPort, message, from, kCommandNumbers, few)) {
          while (all.size() < 120u * solo::kBody) all.insert(all.end(), few.begin(), few.end());
          KP_LOGI("fpvos: built the %s command in %.1f s (%zu bytes to port %d, %zu numbers)", name.c_str(),
                  std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), message.size(),
                  radio ? kp::packet::kRadioPort : kp::packet::kAppPort, kCommandNumbers);
        } else {
          KP_LOGW("fpvos: the %s command cannot be built for %d MHz", name.c_str(), mhz);
        }
        }
      } catch (const std::exception &e) {
        KP_LOGW("fpvos: the %s command could not be built (%s)", name.c_str(), e.what());
      }
      {
        std::lock_guard<std::mutex> g(_own_m);
        _own_done[key] = std::move(all);
      }
      _builders--;  // (last: the object may go now)
    }).detach();
    return 0;
  }

  // A keyframe is asked for again and again, each time with a new message number (the air unit ignores one it has
  // seen), and a command takes seconds to build: kKeySlots of them are built, one at a time, and said in turn. The
  // slot after `last` that is ready, or -1.
  int keyframe_slot(int last) {
    int ready = -1, missing = -1;
    bool building = false;
    {
      std::lock_guard<std::mutex> l(_own_m);
      for (int i = 1; i <= kKeySlots; i++) {
        const int slot = (last + i) % kKeySlots;
        const std::string key = own_key("idr1") + "#" + std::to_string(slot);
        const auto done = _own_done.find(key);
        if (done != _own_done.end()) {
          if (ready < 0 && !done->second.empty()) ready = slot;
        } else if (_own_busy.count(key)) {
          building = true;
        } else if (missing < 0) {
          missing = slot;
        }
      }
    }
    if (!building && missing >= 0) own_command("idr1", nullptr, missing);
    return ready;
  }
  std::vector<uint8_t> keyframe_replies(int slot) { return twice_through("idr1", slot); }
  std::vector<uint8_t> twice_through(const std::string &name, int slot = -1) {  // through its numbers: a tenth of a second
    std::vector<uint8_t> all;
    if (own_command(name, &all, slot) != 1) return {};
    all.resize(std::min(all.size(), 2 * kCommandNumbers * solo::kBody));
    return all;
  }
  // A new choice is a new command and wants a new number (said again, it keeps the one it has).
  void forget_built(const std::string &family) {
    std::lock_guard<std::mutex> l(_own_m);
    for (auto it = _own_done.begin(); it != _own_done.end();)
      if (it->first.find("/" + family) != std::string::npos)
        _own_busy.erase(it->first), it = _own_done.erase(it);
      else
        ++it;
  }
  static constexpr int kKeySlots = 3;
  static constexpr auto kKeyEvery = std::chrono::milliseconds(500);
  static constexpr size_t kCommandNumbers = 8;  // how many sequence numbers a command goes out under, in turn
  void forget_command(const std::string &name) {
    std::lock_guard<std::mutex> l(_own_m);
    _own_done.erase(own_key(name));
    _own_busy.erase(own_key(name));
  }
  std::string own_key(const std::string &name) const { return _own_kind + "/" + std::to_string(_own_mhz) + "/" + std::to_string(_training) + "/" + name; }

  bool is_binding() {
    std::lock_guard<std::mutex> l(_bind_m);
    _bind.step(now_ms());
    return _bind.state == fpvos::BindState::Running;
  }
  static int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
  }
  // A bank's path A, as I, Q pairs.
  static void keep(std::vector<int16_t> &iq, const uint8_t *bank) {
    const uint64_t *w = reinterpret_cast<const uint64_t *>(bank);
    for (int i = 0; i < 8192; i++) iq.push_back(int16_t(wsdr::la_i(w[i]))), iq.push_back(int16_t(wsdr::la_q(w[i])));
  }

  uint32_t _own_id = 0;  // the replies' receiver ID (start() to stop())
  std::atomic<int> _training{-1};  // what the replies' training signal carries: the air unit's (-1: not heard)
  std::atomic<int> _app_mhz{-1}, _move_mhz{0};
  std::atomic<bool> _auto_hop{false};
  std::atomic<int> _set_power{0}, _set_standby{-1}, _set_strips{1}, _strips_seen{0}, _said{0};
  std::atomic<int> _set_profile{fpvos::kProfileBalanced}, _set_max_mcs{-1};
  std::mutex _air_set_m;
  std::array<int32_t, fpvos::kAirSetCount> _air_want = [] {
    std::array<int32_t, fpvos::kAirSetCount> a;
    a.fill(fpvos::kAirSetUnset);
    return a;
  }();
  fpvos::AirPowerControl _air_power;
  fpvos::AirSettingsState _air_settings;
  bool _re_send_mode = false;
  std::mutex _mode_m;
  std::string _mode;    // (as set_mode)
  int _mode_tries = 0;  // (how often it has been said)
  std::atomic<int> _igi{0}, _level{0};  // the receive gain (0: not set yet), and the air unit's level at it
  std::atomic<int64_t> _heard_ms{0};
  float _level_sum = 0;                  // (the decoder's thread)
  int _level_n = 0;
  std::chrono::steady_clock::time_point _told{}, _strips_next{};
  int _strips_asked = 0, _strips_gap = 3;
  std::mutex _air_m;
  ar8030::Osd _air;  // its reports, as the sender wants them
  std::string _dir;
  std::vector<uint8_t> _prog, _hook_code;  // the adapter's programs
  std::atomic<uint64_t> _banks{0};
  std::atomic<int> _want_width{5};                      // MHz (set_width)
  std::atomic<int> _want_narrow{0}, _narrowed{0};  // 10, 5 or 0
  bool _can_narrow = false;                    // the adapter's program can send narrow frames
  bool _wide = false;                                   // (set by start(), before the thread)
  bool _twenty = false;                                 // a 20/40 MHz link: 5 MHz replies, ar8030::Phy20 receives
  bool _forty = false;                                  // up to 40 MHz link: 40 MS/s capture + Phy20(..., 40)
  static constexpr size_t kSetsKept = 8;
  std::map<std::string, Frames> _sets;  // made_set()'s (under _own_m)
  bool _making = false;                 // ... one is being made
  bool _making_slow = false;
  std::atomic<int> _builders{0};  // commands being built
  std::map<std::string, std::vector<uint8_t>> _own_done;
  std::set<std::string> _own_busy;
  std::mutex _own_m;
  int _own_seq = int(std::chrono::steady_clock::now().time_since_epoch() / std::chrono::seconds(1) % 224);  // (not from 0: the air unit remembers)
  int _own_mhz = kFpvosHome;  // the channel they are for (set with _own_kind)
  std::string _own_kind;  // the offset the replies are for: "" (4 MHz), "3", "5" or "10" (set where a command is asked for)
  std::atomic<int64_t> _got_at{0};                      // (now_ms) the last picture
  static constexpr int kLinkLogin = 1, kLinkTaken = 2, kLinkBound = 4;
  std::atomic<bool> _taken_once{false};  // the air unit has taken us, this run
  std::atomic<int> _air_pairing{-1};  // the air unit says it is pairing (-1: not heard)
  std::atomic<int> _bind_return{0};   // MHz to move a newly paired air unit back to
  fpvos::AirState _link;              // (the receiving thread's)
  int _link_said = -1;                // (its last line in the log)
  std::atomic<int> _link_events{0};   // ... for the sender
  std::atomic<int> _want_mhz{0}, _mhz{0}, _looks{0}, _look_ms{0};
  int _found = kFpvosHome;  // where the air unit was heard last (this thread only)
  bool _anyway = false;
  std::atomic<bool> _quit{false}, _want_key{false}, _stuck{false};
  unsigned _unwedge_us = 100;  // (how long the adapter's program waits before it frees a stalled receiver)
  void fall_back_to_slow_wedge() {  // a stream that keeps failing is put back to the setting it was always run with
    if (_unwedge_us >= 2000) return;
    KP_LOGW("fpvos: the stream keeps failing at %u us: the wedge is freed after 2000 us from now on", _unwedge_us);
    _unwedge_us = 2000;
  }
  int _dirty_runs = 0;  // runs ended in a row for a damaged stream
  std::atomic<int> _calibrated{-1};  // the adapter's own power step for the replies' rate
  std::atomic<int> _refreshes{0}, _restarts{0}, _restart_ms{0}, _drift_us{0}, _period_ns{0};
  std::atomic<int> _runs_copies{0}, _runs_still{0}, _runs_damage{0};  // keyframe runs, by what called for them
  std::atomic<int64_t> _copies_at{0};  // (now_ms) when the air unit was last heard sending only copies
  std::atomic<bool> _foreign{false};
  std::mutex _bind_m;
  fpvos::BindControl _bind;
  std::atomic<uint64_t> _replies{0}, _pictures{0};
  std::mutex _m;
  Status _status;
  std::unique_ptr<WifiVideo> _video;
  std::thread _thread;
};

}  // namespace app
