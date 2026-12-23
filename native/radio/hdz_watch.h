// fpvDROID radio: one HDZero watch's decoder. kepyur's HDZero half of the radio (github.com/gilankpam/kepyur,
// GPL-2.0: native/radio/watch_hdz.cpp), here a part of its own. It runs the decoder (dsp/hdz) on up to five threads
// after the DSP thread, as kepyur does:
//   DSP thread         bank(): each bank unpacked (int16 I, Q = the 12-bit value x 16, as the decoder was checked on),
//                      its level read, the better antenna taken (Best), and resampled (40 -> 27 MS/s, or 17 in the
//                      narrow band); while the front end has no lock, the band the samples show (dsp/hdz/band.h)
//   antenna B thread   with Combine: antenna B's delay and resampler; the DSP thread waits for it when its queue is
//                      full (both resamplers must see the same banks)
//   front-end thread   finds and corrects each symbol (FrontEnd::push_sync), kept on the fastest core where one is
//                      and may run at its full clock (thread_placement.h PinRule)
//   equalizer thread   each frame's picture stream from the symbols (FrontEnd::equalize), and the data link (OSD)
//   decode thread      the picture stream to an RGBX frame of the VTX's mode (960 x 720, or 720 x 536 at 90 fps:
//                      dsp/hdz/mode.h), with a helper that takes every other row, and the OSD as a layer over
//                      it, drawn again where it changes (osd_draw.h)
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
#include "bank_holes.h"
#include "diversity.h"
#include "hdz.h"
#include "hdz_gain.h"
#include "osd_draw.h"
#include "resample.h"
#include "select.h"
#include "thread_queue.h"
#include "video.h"

namespace kp {

// Low latency (HdzWatch::Settings::strips): the picture rows (8 lines each) of a strip, ~2 ms of picture: 9 strips a
// 720p60 frame, 7 a 540p90 crop frame, 14 a 1080p30 frame. (kepyur's phone value, 02fcec9.)
constexpr int kHdzStripRows = 10;

class HdzWatch {
public:
  // What the app has set for every HDZero watch: the radio's to keep, each watch's to read as it goes. Any thread.
  struct Settings {
    OsdPainter osd;                     // the OSD over the pictures (Frame::layer): its font
    std::atomic<bool> osd_shown{true};  // ... and whether it is drawn (without a font it is not)
    // Debug (KP_HDZ_PIN): the front-end thread on the fastest core: 1 always, 0 never, -1 when one core is faster
    // than all the others and may run at its full clock (thread_placement.h PinRule). Takes effect within 0.1 s.
    std::atomic<int> pin{-1};
    // Low latency (PictureOpts::strips): each frame goes to the screen in strips of kHdzStripRows picture rows as the
    // equalizer completes them (Frame::y0, y1), instead of whole once its last symbol is in. From the next batch of
    // symbols on.
    std::atomic<bool> strips{false};
    // Blocks received badly keep the picture before for a frame or two instead of flashing, a colour block by itself a
    // little longer (dsp/hdz/blocks.h Hide).
    // From the next picture rows decoded.
    std::atomic<bool> hide{true};
  };
  struct Setup {
    double shift_hz;     // where the carrier is in the stream, from its centre
    Diversity antennas;  // Off: A alone. Combine: both through the decoder. Best: one at a time (dsp/hdz/select.h)
    bool fast_cores;     // its threads kept off the slowest cores (thread_placement.h)
    hdz::Band band = hdz::Band::Wide;  // the wide (every mode but one) or the narrow (540p60)
    bool fill_lost = true;  // banks the stream lost are stood in for (bank()); false: left out, as they once were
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
    // With hiding on (Settings::hide), the picture's blocks decoded since the watch was made, and of those the ones
    // received badly (blocks.h HideCount): none counted with it off, which leaves the doubts out
    uint64_t blocks = 0, bad_blocks = 0;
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

  // frames: its pictures (of the VTX's mode), on its decode thread. keep: offered each finished picture after frames
  // has had it (PictureKeeper: the DVR), whose storage it may swap for a spare of the same size; the next picture is
  // then drawn into the spare, the lines it has not drawn yet in Frame::rest. settings is read for as long as the
  // watch lives.
  HdzWatch(const Setup &setup, const Settings &settings, FrameSink frames, PictureKeeper keep = {});
  ~HdzWatch();
  HdzWatch(const HdzWatch &) = delete;
  HdzWatch &operator=(const HdzWatch &) = delete;

  const Setup &setup() const { return _setup; }
  // Whether its resamplers count in 16-bit floats (hdz::Resampler::Arithmetic::Half: a phone's), for the log.
  bool half_floats() const { return _rs.arithmetic() == hdz::Resampler::Arithmetic::Half; }
  // DSP thread: one bank of the watch (64-bit words, both paths in each: wifi-sdr stream88xx.h), its last sample taken
  // at t_sampled. Returns the bank's level sums: what the gain follows, a stretch at a time (hdz_gain.h HdzLevel).
  // missing: banks the stream lost between the one before and this one (BankOrder; 0: it follows on). Placeholders
  // of their length stand in for them (fill_lost), so that the symbols after them come when they are due.
  // holes: quarters of this bank lost on the way, zeros in their place (BankHoles): stood in for the same way, what
  // came of the bank going on around them, and left out of the level.
  HdzLevel::Looked bank(const std::vector<uint8_t> &words, double t_sampled, uint64_t missing, BankHoles holes);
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
    std::vector<int16_t> iq_b;                // antenna B's bank, on its way to its resampler (_bq only): kBLead
                                              // values of room, then the bank
    double t_sampled = 0;                     // its bank's
    bool lost = false;                        // placeholders for lost samples (stand_in)
  };
  // A lost bank took its samples with it: the symbols after it came sooner than the front end expected, it moved its
  // window and gave up the frame it was in, one frame a lost bank. Placeholders of the bank's length in its place
  // (hdz::placeholders), told to the front end as such, keep every symbol after it where it was due; the few symbols
  // lost show nothing and the frame goes on. A hole longer than hdz::kLostMost is left as it is.
  void fill_lost(uint64_t missing, size_t pairs, double t_sampled);
  void stand_in(size_t pairs, double t_sampled, uint32_t &seed);  // the placeholders for `pairs` lost samples
  HdzLevel::Looked came(const uint8_t *words, size_t pairs, double t_sampled);  // samples that came (bank())
  void send_bank(size_t pairs, double t_sampled, bool lost);  // _iq (and _iq_b) resampled, on to the front end
  uint64_t _filled = 0;  // banks stood in for so far (the log's count)
  uint64_t _holed = 0;   // ... and banks whose holes were (bank())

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
  static constexpr size_t kBehind = 10;          // batches waiting, 2 ms: the equalizer has fallen behind

  bool two() const { return _setup.antennas == Diversity::Combine; }  // both antennas go through the decoder
  bool best() const { return _setup.antennas == Diversity::Best; }    // one at a time: _sel picks
  bool uses_b() const { return _setup.antennas != Diversity::Off; }   // either way, antenna B's samples are read
  // Antenna B's bank sits in its vector (_iq_b, then Block::iq_b) after room for B's delay, so that with both antennas
  // through the decoder B's thread has the delayed bank without moving it (hdz::AntennaPrep::process_ahead; Best reads
  // B where it is). The room is 32 bytes where the delay takes 24: the unpack stores 32 bytes at a time, and with 24
  // every second store would straddle two cache lines: 84 M cycles a second more on an LG G7's DSP thread.
  static constexpr size_t kBLead = 16;
  static_assert(kBLead >= 2 * hdz::AntennaPrep::SKEW);
  HdzLevel::Looked read_level();
  void to_front_end(Block &&blk);
  void recycle(Block &blk);
  void resample_b_loop();
  void frontend_loop();
  void equalize_loop();
  void decode_loop();

  const Setup _setup;
  const Settings &_set;
  const FrameSink _frames;
  const PictureKeeper _keep;
  std::atomic<bool> _stop{false};

  // the DSP thread's (bank())
  hdz::Resampler _rs;
  hdz::AntennaSelect _sel;
  std::vector<int16_t> _iq, _iq_b;        // the bank as int16 I, Q (the 12-bit value x 16), each antenna (B's from
                                          // _iq_b[kBLead] on)
  hdz::BandProbe _probe;                  // while the front end has no lock: the band its samples show
  std::atomic<hdz::Band> _band;           // band()
  HdzLevel _lv;                           // the status's level, a stretch at a time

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
  std::atomic<float> _signal[2] = {};   // Best: each antenna's signal over its own noise (hdz::AntennaSelect::signal)
  std::atomic<uint64_t> _switches{0}, _repins{0};
  std::atomic<double> _load_b{0}, _load_fe{0}, _load_eq{0}, _load_decode{0};
  std::atomic<float> _fps{0};
  std::atomic<int64_t> _last_frame_ms{-1};
  hdz::HideCount _judged;  // Status::blocks, bad_blocks: what the decode thread's Hide judged
  mutable std::mutex _fm;  // _stat (a lock of its own: the decode thread holds _sm for each frame's copy of _osd)
  hdz::Status _stat{};     // the front end's, after its last block (frontend_loop)
  mutable std::mutex _sm;  // the status's values below
  hdz::Osd _osd{};         // the data link's (the OSD screen), as the equalizer thread last had it
  double _level = 0, _level_a = 0, _level_b = 0;

  std::vector<std::thread> _threads;
};

}  // namespace kp
