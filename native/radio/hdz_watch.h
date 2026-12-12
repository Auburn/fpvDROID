// fpvDROID radio: one HDZero watch's decoder. kepyur's HDZero half of the radio (github.com/gilankpam/kepyur,
// GPL-2.0: native/radio/watch_hdz.cpp), here a part of its own. It runs the decoder (dsp/hdz) on up to five threads
// after the DSP thread, as kepyur does:
//   DSP thread         bank(): each bank unpacked (int16 I, Q = the 12-bit value x 16, as the decoder was checked on),
//                      its level read, the better antenna taken (Best), and resampled (40 -> 27 MS/s, or 17 in the
//                      narrow band); while the front end has no lock, the band the samples show (dsp/hdz/band.h)
//   antenna B thread   with Combine: antenna B's delay and resampler; the DSP thread waits for it when its queue is
//                      full (both resamplers must see the same banks)
//   front-end thread   finds and corrects each symbol (FrontEnd::push_sync), kept on the fastest core where one is
//                      and may run at its full clock (PinRule)
//   equalizer thread   each frame's picture stream from the symbols (FrontEnd::equalize), and the data link (OSD)
//   decode thread      the picture stream to an RGBX frame of the VTX's mode (960 x 720, or 720 x 536 at 90 fps:
//                      dsp/hdz/mode.h), with a helper that takes every other row, and the OSD drawn into it
//                      (osd_draw.h)
// No single core keeps up with the whole decoder, and a Quest 3S core at 1.65 GHz not even with the front end and the
// equalizer together (dsp/hdz/README.md). Each queue loses its oldest entry when full, never waits (but B's).
//
// An HdzWatch is one watch with one use of the antennas. Its threads start with it and end with it, so nothing of a
// watch outlives it: the radio makes one with the watch's first bank, another when Diversity changes (the new
// decoder locks within a frame or two), and lets it go with the watch.
#pragma once
#include <algorithm>
#include <atomic>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "band.h"
#include "diversity.h"
#include "hdz.h"
#include "osd_draw.h"
#include "resample.h"
#include "select.h"
#include "thread_queue.h"
#include "video.h"

namespace kp {

// Low latency (HdzWatch::Settings::strips): the picture rows (8 lines each) of a strip, ~2 ms of picture: 9 strips a
// 720p60 frame, 7 a 540p90 crop frame, 14 a 1080p30 frame. (kepyur's phone value, 02fcec9.)
constexpr int kHdzStripRows = 10;

// Whether an HDZero watch's front-end thread is kept on the fastest core: decided again at every look its thread takes
// at its place, ten a second (hdz_watch.cpp, CorePin), from the debug switch and from the clock that core may run at.
//
// The pin is for a phone with one core faster than all the others (a Pixel 8 Pro's cpu8): the one core with room to
// spare for the front end (dsp/hdz/README.md). Android keeps the USB stream thread on that core too, 63 to 68 % of it
// and mostly in the kernel, so pinned the two share it, the core 84 to 96 % busy. At its full 2.91 GHz that goes well
// (0 to 96 banks lost in a run of a minute or less, about what unpinned runs lose). But the phone lowers the clock
// the core is allowed (cpufreq's scaling_max_freq) as it warms, from a battery at about 32 C with its thermal status
// still 0, and at 1.9 to 2.4 GHz the two do not always fit on it: two of five such runs pinned had a storm of lost
// banks (2441 in 44 s; 6960 in a minute, 0 to 9 fps for 15 s at 1.9 GHz), where three unpinned on the phone as warm,
// the front end on a mid core, lost 1 to 126 banks and held 60 fps (720p60, 2026-12-11; 1080p30 on 2026-12-09: 542
// banks lost and 2 fps pinned, 151 and 29 fps unpinned). So the thread is pinned only while the core is allowed kFull
// of its top clock or more: a step down to 2850 MHz keeps it, 2687 and under let it go. The pin goes at the first look
// that finds less, and comes back when kBackLooks looks in a row have found the clock whole again: a phone on the edge
// of throttling takes the clock away and gives it back by the second, and the thread should not change cores as
// often. A change of pin is a change of the thread's affinity and nothing else: no queue, no decoder and nothing of
// the stream is touched by it.
struct PinRule {
  static constexpr double kFull = 0.95;  // of the core's top clock (cpufreq's cpuinfo_max_freq)
  static constexpr int kBackLooks = 50;  // 5 s
  bool pinned = false;
  int whole = kBackLooks - 1;  // looks in a row that found the clock whole (as made: the first look decides)

  // The rule one look on. mode: HdzWatch::Settings::pin (1: always, 0: never, -1: by the clock); alone: one core is
  // faster than all the others; allowed: the clock that core may run at now, as a share of its top clock (1 where
  // it cannot be read: then as if nothing lowered it).
  PinRule after(int mode, bool alone, double allowed) const {
    PinRule r;  // (forced, or no such core: nothing is remembered, and the first look after it decides again)
    if (mode >= 0 || !alone) {
      r.pinned = mode > 0;
    } else if (allowed < kFull) {
      r.whole = 0;
    } else {
      r.whole = std::min(whole + 1, kBackLooks);
      r.pinned = pinned || r.whole >= kBackLooks;
    }
    return r;
  }
};

class HdzWatch {
public:
  // What the app has set for every HDZero watch: the radio's to keep, each watch's to read as it goes. Any thread.
  struct Settings {
    OsdPainter osd;                     // the OSD into the pictures: its font
    std::atomic<bool> osd_shown{true};  // ... and whether it is drawn (without a font it is not)
    // Debug (KP_HDZ_PIN): the front-end thread on the fastest core: 1 always, 0 never, -1 when one core is faster
    // than all the others and may run at its full clock (PinRule). Takes effect within 0.1 s.
    std::atomic<int> pin{-1};
    // Low latency (PictureOpts::strips): each frame goes to the screen in strips of kHdzStripRows picture rows as the
    // equalizer completes them (Frame::y0, y1), instead of whole once its last symbol is in. From the next batch of
    // symbols on.
    std::atomic<bool> strips{false};
  };
  struct Setup {
    double shift_hz;     // where the carrier is in the stream, from its centre
    Diversity antennas;  // Off: A alone. Combine: both through the decoder. Best: one at a time (dsp/hdz/select.h)
    bool fast_cores;     // its threads kept off the slowest cores (thread_placement.h)
    hdz::Band band = hdz::Band::Wide;  // the wide (every mode but one) or the narrow (540p60)
  };
  // The watch as the status and the log show it. As made: a watch before its first bank.
  struct Status {
    Diversity antennas = Diversity::Off;
    hdz::Band band = hdz::Band::Wide;  // Setup::band: the band watched
    hdz::Status fe{};        // the front end's: lock, carrier, clock, EVM, frames, the VTX's mode
    // The VTX's mode where its status packet names one the decoder does not take (dsp/hdz/mode.h, undecoded_mode):
    // then the front end gives no frame (fe.held counts them), and this mode is named in place of fe.mode. nullptr
    // otherwise.
    const hdz::StatusMode *undecoded = nullptr;
    // The shape the goggles would show the mode's picture at, "4:3" or "16:9" (dsp/hdz/mode.h picture_aspect);
    // nullptr while not known.
    const char *aspect = nullptr;
    float snr_db[2] = {};    // each antenna's signal over noise (0: none). Best: the idle one's is an estimate
    int active = -1;         // Best: the antenna receiving (0 = A, 1 = B); -1: not Best
    uint64_t switches = 0;   // Best: its changes of antenna
    double level = 0, level_a = 0, level_b = 0;  // the last stretch's level (rms): the stronger antenna's, each one's
    float fps = 0;
    int64_t frame_age_ms = -1;  // since the decoder last finished a frame; -1: none yet
    double load_b = 0, load_fe = 0, load_eq = 0, load_decode = 0;  // each thread's share of its time
    uint64_t dropped_fe = 0, dropped_eq = 0, dropped_decode = 0;   // lost to each full queue, since the watch was made
    uint64_t repins = 0;     // times Android moved the front end off its core, or one of the threads off its cores
    uint64_t link_packets = 0, link_bad = 0;  // the data link: packets with both checksums right; headers that failed
    std::string fc;          // the flight controller's name as the VTX sends it ("BTFL"; none without one)
    int osd_cols = 0, osd_rows = 0;
    // The keys every watch has in the radio's status, as HDZero fills them ("decode_load": its busiest thread after
    // the DSP thread; "snr_db"; "video": "locked" says a picture is coming, "std" std_name(), "rate" rate(), and
    // while a picture is coming and its shape is known, "aspect"; "antennas"), then its own detail: "hdz" (the
    // decoder, its threads, "mode", "decoded": false while undecoded, "band": 27 or 17, its MS/s) and "link" (the
    // data link). Each begins with a comma.
    void json(std::ostream &o) const;
    // A picture is coming: what "video" calls locked, and when the picture's shape is said. (The front end's lock is
    // its timing alone, which comes and goes on a transmitter a channel away with no frame decoded, and of a VTX in a
    // mode the decoder does not take the front end gives no frame.)
    bool picture() const { return fe.locked && fps > 0 && !undecoded; }
    // "720p60", "540p90 crop", "1080p30" (dsp/hdz/mode.h), or undecoded's ("1080p24")
    const char *mode_name() const { return undecoded ? undecoded->name : fe.mode->name; }
    // "HDZero 720p60", "HDZero 540p90 crop", "HDZero 1080p30" (mode_name)
    std::string std_name() const { return std::string("HDZero ") + mode_name(); }
    // The picture's frames a second: the mode's (Mode::fps: 59.9991, 90, 30.0008); 0 for undecoded's, of which no
    // frame is shown
    double rate() const { return undecoded ? 0 : fe.mode->fps(); }
    std::string log() const;  // the same for the log, in a line
  };

  // frames: its pictures (of the VTX's mode), on its decode thread. settings is read for as long as the watch lives.
  HdzWatch(const Setup &setup, const Settings &settings, FrameSink frames);
  ~HdzWatch();
  HdzWatch(const HdzWatch &) = delete;
  HdzWatch &operator=(const HdzWatch &) = delete;

  const Setup &setup() const { return _setup; }
  // DSP thread: one bank of the watch (64-bit words, both paths in each: wifi-sdr stream88xx.h), its last sample taken
  // at t_sampled. Returns the samples' level (rms in 12-bit ADC units, the stronger antenna's) each time another
  // HdzGain::kStretchS of them is in: what the gain follows (hdz_gain.h).
  std::optional<double> bank(const std::vector<uint8_t> &words, double t_sampled);
  Status status() const;  // any thread
  // What its full queues have lost since it was made: blocks of samples, batches of symbols and frames (Status's
  // dropped_fe + dropped_eq + dropped_decode). Any thread.
  uint64_t lost() const { return _fq.dropped() + _eq.dropped() + _dq.dropped(); }
  // Its busiest thread's share of its time, as last measured (Status's loads). Any thread.
  double load() const { return std::max({_load_b.load(), _load_fe.load(), _load_eq.load(), _load_decode.load()}); }
  // What waits in its queues now: blocks of samples for the front end (with those still on their way through antenna
  // B's resampler), batches of symbols for the equalizer, frames (or strips) for the decoder. A caller that can hold
  // its banks back while these are long loses nothing to a full queue: the tests do, on a computer slower than the
  // adapter. Any thread.
  struct Queued {
    size_t blocks = 0, batches = 0, frames = 0;
  };
  Queued queued() const { return {_bq.size() + _fq.size(), _eq.size(), _dq.size()}; }
  // The band its samples show while its front end has no lock (dsp/hdz/band.h BandProbe: two stretches of 3.3 ms in a
  // row, a quarter of a second apart): another than Setup::band means the VTX is in the other band, and the watch must
  // be made again for it. Setup::band until then. Any thread.
  hdz::Band band() const { return _band; }

private:
  // 27 MS/s samples on their way to the front end, one block per bank
  struct Block {
    std::vector<std::complex<float>> y, y_b;  // y_b: antenna B, the same length (empty with one antenna)
    std::vector<int16_t> iq_b;                // antenna B's bank, on its way to its resampler (_bq only)
    double t_sampled = 0;                     // its bank's
  };
  // the front end's symbols on their way to the equalizer, one batch per block, with the front end that made them
  struct Batch {
    std::shared_ptr<hdz::FrontEnd> fe;
    std::vector<hdz::EqIn> syms;
    bool gap = false;  // batches before this one were lost: the frame in progress is lost
    double t_sampled = 0;
  };
  // one frame's picture stream on its way to the decoder, or a strip of it
  struct Cells {
    std::vector<uint8_t> cells;             // of picture rows row0 <= r < row1, from row0's first cell
    const hdz::Mode *mode = &hdz::k720p60;  // how the cells make a picture
    int row0 = 0, row1 = 0;
    LineTimes times{};                      // when their lines were taken (0: not known)
  };
  static constexpr size_t kBQueue = 16;          // ~3 ms
  static constexpr size_t kFrontEndQueue = 256;  // ~50 ms
  static constexpr size_t kEqQueue = 256;        // ~50 ms, about 5 symbols (43 kB) each
  static constexpr size_t kDecodeQueue = 4;      // frames (a strip joins the one of its frame still queued)

  bool two() const { return _setup.antennas == Diversity::Combine; }  // both antennas go through the decoder
  bool best() const { return _setup.antennas == Diversity::Best; }    // one at a time: _sel picks
  bool uses_b() const { return _setup.antennas != Diversity::Off; }   // either way, antenna B's samples are read
  std::optional<double> read_level();
  void to_front_end(Block &&blk);
  void recycle(Block &blk);
  void resample_b_loop();
  void frontend_loop();
  void equalize_loop();
  void decode_loop();

  const Setup _setup;
  const Settings &_set;
  const FrameSink _frames;
  std::atomic<bool> _stop{false};

  // the DSP thread's (bank())
  hdz::Resampler _rs;
  hdz::AntennaSelect _sel;
  std::vector<int16_t> _iq, _iq_b;        // the bank as int16 I, Q (the 12-bit value x 16), each antenna
  hdz::BandProbe _probe;                  // while the front end has no lock: the band its samples show
  std::atomic<hdz::Band> _band;           // band()
  double _lv_power = 0, _lv_power_b = 0;  // sum of I^2 + Q^2 over the stretch so far, each antenna
  size_t _lv_samples = 0;

  // from thread to thread, and the buffers that go round with each queue
  ThreadQueue<Block> _bq{kBQueue};        // to antenna B's resampler: the one the DSP thread waits for
  ThreadQueue<Block> _fq{kFrontEndQueue};
  ThreadQueue<Batch> _eq{kEqQueue};
  ThreadQueue<Cells> _dq{kDecodeQueue};
  Pool<std::vector<int16_t>> _bpool{kBQueue};
  Pool<std::vector<std::complex<float>>> _ypool{2 * kFrontEndQueue};
  Pool<std::vector<hdz::EqIn>> _epool{kEqQueue};
  Pool<std::vector<uint8_t>> _cpool{2 * kDecodeQueue};

  // what the threads tell each other, and the status
  std::atomic<bool> _fe_locked{false};  // the front-end thread, after every block: its lock, and the antenna in
  std::atomic<float> _fe_reading{0};    // use's signal over noise, dB (what Best's selector goes by)
  std::atomic<int> _active{-1};         // Status::active
  std::atomic<uint64_t> _switches{0}, _repins{0};
  std::atomic<double> _load_b{0}, _load_fe{0}, _load_eq{0}, _load_decode{0};
  std::atomic<float> _fps{0};
  std::atomic<int64_t> _last_frame_ms{-1};
  mutable std::mutex _sm;  // the status's values below
  hdz::Status _stat{};     // the front end's, every 0.1 s
  hdz::Osd _osd{};         // the data link's (the OSD screen), as the equalizer thread last had it
  double _level = 0, _level_a = 0, _level_b = 0;

  std::vector<std::thread> _threads;
};

}  // namespace kp
