// fpvDROID radio: the watch's debug recording, the samples as they came in (Radio::record(), the Signal tab's IQ
// capture, for kp_replay).
#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace kp {

// Saves the next `seconds` of a watch, both antennas, as PREFIX.pk48: the bank's words as the stream gave them, packed
// losslessly as wifi-sdr's pk48 (capture_pack.h). Then PREFIX.json beside it, in the keys wsdr_probe writes for pk48
// (wifi-sdr's README, "Recording format"), which kp_replay reads the rate and the centre from, on one line:
//   {"format":"pk48","sample_rate":40000000,"centre_hz":5770000000,"shift_hz":-1000000,"samples":40000000,
//    "source":"fpvDROID watch","gain_db":15,"pk48":"PREFIX.pk48","path":"ab","dma":4,"seq":"PREFIX.seq",
//    "bank_samples":8192,"left_out":0}
// (the names without the folder: the files are beside it). samples: the instants the .pk48 holds (its last bank is
// filled out with zeros); bank_samples: its banks'. And PREFIX.seq: the number of every bank in it (BankMeta::seq,
// 4 bytes each as the machine has them), so that the recording shows where the stream lost banks while it was made:
// their samples are not in it, and the numbers step over them (a number going back: the stream restarted).
// kp_replay and hdz_replay --seq stand placeholders in for the lost banks, as the app's watches do.
//
// Three threads share the work, so that the DSP thread never waits for the storage. 320 MB a second of words at
// 40 MS/s is more than some phones' storage takes: written as they came (two .cs16 files, from the DSP thread, up to
// 1.1.0) an LG G7 took the first 3 s of a 10 s capture into Android's cache, then held the DSP thread up, which lost
// half of every 100 ms of the live stream and of the recording (19 % and 38 % of the banks). Now:
//  - the DSP thread copies a bank's words onto a queue (kRawQueueBytes at most);
//  - the packer takes them from there and packs them (pk48 leaves 1.3 to 3.3 times fewer bytes, more for a weak
//    signal), into chunks of kChunkBytes held in memory, as many as the packed budget allows: half of the memory the
//    phone has free when the recording begins (/proc/meminfo's MemAvailable), kPackedMost at most;
//  - the writer writes the chunks out as fast as the storage takes them, and gives their memory back.
// So a capture the storage cannot keep up with is held in memory, and written out after the stream part of it has
// ended. Only when the packed budget is full too does the packer wait, the queue fill, and the DSP thread leave a bank
// out of the recording, and of it alone: the picture goes on. Such a bank is counted (left_out) and shows in the .seq
// as a bank lost on the way.
//  - A request is taken up by the next bank (only a watch gives banks), and its seconds are counted at that bank's
//    rate: whole banks from there, the last one cut to fit, a bank left out counting as one written. The .json's
//    rate, centre and shift are that first bank's (a retune or a fallback to 20 MS/s during a recording goes on into
//    the same file, unmarked); its gain is the one the receiver had last been given when the last bank came.
//  - A request made while a recording is under way (its file still being written) waits for it to end. Of several
//    waiting, the last counts, and seconds <= 0 takes back the one waiting.
//  - PREFIX.pk48 cannot be opened: the request is dropped (logged). PREFIX.seq cannot: none, and the .json does not
//    name one. A write that fails: the banks from there on are left out.
//  - close() (the radio closing, and the destructor): a recording cut short keeps what was taken, and its .json says
//    so: ...,"cut_short":true} (its gain the one of the last bank taken). A request still waiting stays for the next
//    watch. It does not wait for what is held in memory to be written out (seconds of it, where the storage is slow):
//    the packer and the writer finish that by themselves, the recording under way until they have, and the destructor
//    waits for them.
//
// progress() says how the recordings stand, for the app (Radio::recording_json, the Signal tab's IQ capture): the
// request waiting, the recording under way and how far it has got (its seconds of the stream taken, and then the
// share of it written out), and how the last one ended. A recording is under way until its files are written and
// closed.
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
    double written = 0;              // ... the share of what was taken that is written out (0..1)
    std::string last;                // the last recording to end ("": none yet)
    End last_end = End::None;        // ... and how
    uint64_t left_out = 0;           // banks left out of the one under way, or else the last (see above)
  };

  // The tests' own limits: raw_bytes, the most of the words queued; packed_bytes, the packed budget (0: half of the
  // phone's free memory, as above).
  explicit Recording(size_t raw_bytes = kRawQueueBytes, size_t packed_bytes = 0)
      : _raw_bytes(raw_bytes), _packed_asked(packed_bytes) {}
  ~Recording() { close(), join(); }
  Recording(const Recording &) = delete;
  Recording &operator=(const Recording &) = delete;

  // Save the next `seconds` of the watch as PREFIX.pk48 and the rest (prefix: a path without the extension).
  void request(double seconds, const std::string &prefix);
  // A watched bank: s, its stream; seq, its number in the stream; words, its n instants as the stream gave them, a
  // 64-bit LA word each (capture_pack.h).
  void bank(const Stream &s, uint32_t seq, const uint8_t *words, size_t n);
  // A recording under way ends here, cut short (its file still to be written out: see above).
  void close();
  Progress progress();

private:
  // A bank's words on the way to the packer.
  struct Queued {
    std::vector<uint64_t> words;  // a bank's worth: n of the stream's, room for the rest
    size_t n = 0;
    uint32_t seq = 0;
  };
  // Packed banks on the way to the writer.
  struct Chunk {
    std::unique_ptr<uint8_t[]> bytes;  // kChunkBytes
    size_t used = 0;
    std::vector<uint32_t> seqs;  // its banks' numbers
    uint64_t samples = 0;        // the stream's in them
  };
  bool begin(const Stream &s, size_t bank);
  void join();  // the packer and the writer, once they are done
  void end(End how);  // the DSP thread's part of the recording is over: the packer and the writer finish it
  void pack_loop();   // the packer thread
  void new_chunk(Chunk &c);  // c a fresh chunk, once the budget has room for it
  void hand_on(Chunk &c);    // c to the writer
  void write_loop();  // the writer thread
  void write_back(bool last);  // what was written sent to the storage and let go from the cache (see the .cpp)
  void finish();      // the writer's last: the files closed, the .json written
  void ended(End how);  // under _m

  std::mutex _m;  // the request, and what progress() reads but the atomics
  double _req_s = 0;
  std::string _req_prefix;

  // the recording under way, the DSP thread's
  bool _taking = false;  // its banks are being taken
  size_t _bank = 0;      // samples in its banks (the first one's)
  uint64_t _left = 0;
  // ... and the packer's and the writer's (set up before they start)
  FILE *_pk = nullptr, *_seq = nullptr;  // PREFIX.pk48, PREFIX.seq
  std::string _prefix;
  Stream _first{};  // the stream of its first bank
  uint64_t _samples = 0;  // the samples written
  double _end_gain_db = 0;  // the gain as of the last bank taken (the DSP thread's until end())
  bool _write_failed = false;
  int64_t _sent_to = 0, _freed_to = 0;  // the writer's: the .pk48 sent to the storage, and let go of, to here
  double _ended_t = 0;  // when the DSP thread ended it (steady clock, s), for the log
  std::thread _packer, _writer;

  // between the DSP thread and the packer: the banks queued, buffers to take, and how the recording ends
  const size_t _raw_bytes;
  std::mutex _qm;
  std::condition_variable _qcv;
  std::deque<Queued> _q;
  std::vector<std::vector<uint64_t>> _free;  // buffers packed, for the next banks
  size_t _held = 0;                          // buffers there are (queued, being packed, free)
  size_t _most_queued = 0;                   // the most queued at once, for the log
  End _end = End::None;                      // set: no more banks come

  // between the packer and the writer: the chunks packed, and how many may be held
  const size_t _packed_asked;
  std::mutex _cm;
  std::condition_variable _ccv;
  std::deque<Chunk> _chunks;
  size_t _chunks_held = 0, _chunks_most = 0, _most_held = 0;  // held (queued or being written), allowed, the most held
  bool _packed_all = false;  // the packer is done: no more chunks come

  // for progress()
  std::atomic<uint64_t> _done{0};      // samples taken, as of the last bank
  std::atomic<uint64_t> _written{0};   // samples written out (or given up, a write having failed)
  std::atomic<uint64_t> _left_out{0};  // banks left out (counted by the writer too, after a failed write)
  uint64_t _total = 0;                 // the samples it will have
  bool _busy = false;
  std::string _last;
  End _last_end = End::None;
};

}  // namespace kp
