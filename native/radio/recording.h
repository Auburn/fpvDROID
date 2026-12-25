// fpvDROID radio: the watch's debug recording, the samples as they came in (Radio::record(), the Signal tab's IQ
// capture, for kp_replay).
#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

namespace kp {

// Saves the next `seconds` of a watch, both antennas, as PREFIX.pk48: the bank's words as the stream gave them, packed
// losslessly as wifi-sdr's pk48 (capture_pack.h). Then PREFIX.json beside it, in the keys wsdr_probe writes for pk48
// (wifi-sdr's README, "Recording format"), which kp_replay reads the rate and the centre from, on one line:
//   {"format":"pk48","sample_rate":40000000,"centre_hz":5770000000,"shift_hz":-1000000,"samples":40000000,
//    "source":"fpvDROID watch","gain_db":15,"pk48":"PREFIX.pk48","path":"ab","dma":4,"seq":"PREFIX.seq",
//    "bank_samples":8192,"left_out":0}
// (the names without the folder: the files are beside it; the .pk48 may be in a file the caller gives instead, where
// it is an entry of a .zip: request()). samples: the instants the .pk48 holds (its last bank is
// filled out with zeros); bank_samples: its banks'. And PREFIX.seq: the number of every bank in it (BankMeta::seq,
// 4 bytes each as the machine has them), so that the recording shows where the stream lost banks while it was made:
// their samples are not in it, and the numbers step over them (a number going back: the stream restarted).
// kp_replay and hdz_replay --seq stand placeholders in for the lost banks, as the app's watches do.
//
// Three threads share the work, so that the DSP thread never waits for the storage. 320 MB a second of words at
// 40 MS/s is more than some phones' storage takes: written as they came (two .cs16 files, from the DSP thread, up to
// 1.1.0) an LG G7 took the first 3 s of a 10 s capture into Android's cache, then held the DSP thread up, which lost
// half of every 100 ms of the live stream and of the recording (19 % and 38 % of the banks). Now each recording has
// its own two threads and two queues (thread_queue.h, recording.cpp's Take):
//  - the DSP thread copies a bank's words onto the first queue (kRawQueueBytes of them at most);
//  - the packer takes them from there and packs them (pk48 leaves 1.3 to 3.3 times fewer bytes, more for a weak
//    signal) into chunks of kChunkBytes, onto the second queue: as many as the packed budget allows, half of the
//    memory the phone has free when the recording begins (/proc/meminfo's MemAvailable), kPackedMost at most;
//  - the writer writes the chunks out as fast as the storage takes them, and gives their memory back.
// So a capture the storage cannot keep up with is held in memory, and written out after the stream part of it has
// ended. Only when the packed budget is full too does the packer wait, the first queue fill, and the DSP thread leave
// a bank out of the recording, and of it alone: the picture goes on. Such a bank is counted (left_out) and shows in
// the .seq as a bank lost on the way.
//  - A request is taken up by the next bank (only a watch gives banks), and its seconds are counted at that bank's
//    rate: whole banks from there, the last one cut to fit, a bank left out counting as one written. The .json's
//    rate, centre and shift are that first bank's (a retune or a fallback to 20 MS/s during a recording goes on into
//    the same file, unmarked); its gain is the one the receiver had last been given when the last bank came.
//  - A request made while a recording is under way (its file still being written) waits for it to end. Of several
//    waiting, the last counts, and seconds <= 0 takes back the one waiting.
//  - PREFIX.pk48 cannot be opened, or the file given is none: the request is dropped (logged). PREFIX.seq cannot: none, and the .json does not
//    name one. A write that fails: the banks from there on are left out.
//  - close() (the radio closing, and the destructor): a recording cut short keeps what was taken, and its .json says
//    so: ...,"cut_short":true} (its gain the one of the last bank taken). A request still waiting stays for the next
//    watch. It does not wait for what is held in memory to be written out (seconds of it, where the storage is slow):
//    the packer and the writer finish that by themselves, the recording under way until they have, and the destructor
//    waits for them.
//
// progress() says how the recordings stand, for the app (Radio::recording_json, the Signal tab's IQ capture): the
// request waiting, the recording under way and how far it has got (its seconds of the stream taken; then, once all
// are, the share of them written out), and how the last one ended, with the .pk48's length and CRC-32. A recording is
// under way until its files are written and closed.
//
// request() and progress() are for any thread; bank() and close() are the DSP thread's (close() once it has stopped).
class Recording {
public:
  // The words queued for the packer, at most: 0.2 s at 40 MS/s (it packs several times as fast as they come).
  static constexpr size_t kRawQueueBytes = size_t(64) << 20;
  // The packed bytes held for the writer: in chunks of this many, kPackedMost of them at most, and where the phone's
  // free memory cannot be read, kPackedUnknown.
  static constexpr size_t kChunkBytes = size_t(4) << 20;
  static constexpr size_t kPackedMost = size_t(1) << 30, kPackedUnknown = size_t(256) << 20;
  // The writer sends what it has written to the storage, and lets it go from Android's cache, this many at a time.
  static constexpr size_t kWriteBackBytes = size_t(32) << 20;

  // What a bank's samples were taken with: the stream's rate, its hardware centre and the carrier's offset from that
  // (Hz), and the gain the receiver had last been given (dB).
  struct Stream {
    double fs, centre_hz, shift_hz, gain_db;
  };
  // How a recording ended: whole; cut short by close() (what was taken stays, its .json saying so); or never begun,
  // its PREFIX.pk48 not to be opened (nothing written).
  enum class End { None, Whole, Cut, Failed };
  // "none", "whole", "cut", "failed".
  static const char *name(End how);
  // The recordings by their prefixes: the one asked for, the one under way, the last to end.
  struct Progress {
    std::string waiting;             // the request waiting for a bank to take it up ("": none)
    std::string busy;                // the recording under way ("": none)
    double done_s = 0, total_s = 0;  // ... the seconds of it taken, of those it will have
    bool writing_out = false;        // ... all of them taken (or cut short), the rest being written out
    double written = 0;              // ... the share of what was taken that is written out (0..1)
    std::string last;                // the last recording to end ("": none yet)
    End last_end = End::None;        // ... and how
    uint64_t last_bytes = 0;         // ... its .pk48's bytes (a write that failed partway leaves others behind them)
    uint32_t last_crc = 0;           // ... and their CRC-32, as a .zip has it (crc32.h)
  };

  // A file open for writing, closed with this (-1: none).
  class File {
  public:
    File() = default;
    explicit File(int fd) : _fd(fd) {}
    File(File &&o) noexcept : _fd(std::exchange(o._fd, -1)) {}
    File &operator=(File &&o) noexcept {
      std::swap(_fd, o._fd);
      return *this;
    }
    ~File();
    int fd() const { return _fd; }

  private:
    int _fd = -1;
  };

  // The tests' own limits: raw_bytes, the most of the words queued; packed_bytes, the packed budget (0: half of the
  // phone's free memory, as above).
  explicit Recording(size_t raw_bytes = kRawQueueBytes, size_t packed_bytes = 0);
  ~Recording();
  Recording(const Recording &) = delete;
  Recording &operator=(const Recording &) = delete;

  // Save the next `seconds` of the watch as PREFIX.pk48 and the rest (prefix: a path without the extension). fd >= 0:
  // the .pk48 goes into that file instead, from where it stands (the recording takes a descriptor of its own: the
  // caller may close its own at once): the app's IQ capture has it written straight into its .zip (CaptureZip.kt), so
  // that no second copy of gigabytes is made afterwards.
  void request(double seconds, const std::string &prefix, int fd = -1);
  // A watched bank: s, its stream; seq, its number in the stream; words, its n instants as the stream gave them, a
  // 64-bit LA word each (capture_pack.h).
  void bank(const Stream &s, uint32_t seq, const uint8_t *words, size_t n);
  // A recording under way ends here, cut short (its file still to be written out: see above).
  void close();
  Progress progress();

private:
  class Take;  // one recording: its files, its queues, its packer and writer (recording.cpp)
  struct Request {
    double seconds = 0;  // (0: none)
    std::string prefix;
    bool given = false;  // the .pk48 goes into `file` ...
    File file;           // ... (none: it could not be taken)
  };
  bool begin(const Stream &s, size_t bank);

  const size_t _raw_bytes, _packed_bytes;
  std::mutex _m;  // the request, and _take's place (the DSP thread's to change)
  Request _req;
  std::unique_ptr<Take> _take;  // the recording under way, or the last one, kept until the next begins
  Progress _before;             // the one before _take, as progress() has the last to end
};

}  // namespace kp
