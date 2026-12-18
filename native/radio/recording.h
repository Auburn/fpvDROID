// fpvDROID radio: the watch's debug recording, the samples as they came in (Radio::record(), for kp_replay).
#pragma once
#include <atomic>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace kp {

using cf = std::complex<float>;

// Saves the next `seconds` of a watch: path A as PREFIX.cs16 and path B as PREFIX_b.cs16 (I and Q as int16 pairs,
// the LA value << 4, as wsdr_probe writes .cs16), then PREFIX.json beside them, which kp_replay reads the rate and
// the centre from, on one line:
//   {"format":"cs16","sample_rate":40000000,"centre_hz":5770000000,"shift_hz":-1000000,"samples":40000000,
//    "source":"fpvDROID watch","gain_db":15,"path_b":"PREFIX_b.cs16"}
// path_b without the folder (the file is beside it, as Play RX writes it), and only when PREFIX_b.cs16 was written.
// PREFIX_b.cs16 has no .json of its own: kp_replay takes PREFIX.json for it, the paths' rate and centre being one.
// And PREFIX.seq: the number of every bank written (BankMeta::seq, 4 bytes each as the machine has them), so that
// the recording shows where the stream lost banks while it was made: their samples are not in it, and the numbers
// step over them (a number going back: the stream restarted). The .json names it, and always says the samples a
// bank has:
//   ...,"seq":"PREFIX.seq","bank_samples":8192}
// hdz_replay --seq stands placeholders in for the lost banks, as the app's HDZero watch does.
//  - A request is taken up by the next bank (only a watch gives banks), and its seconds are counted at that bank's
//    rate: whole banks from there, the last one cut to fit. The .json's rate, centre and shift are that first
//    bank's (a retune or a fallback to 20 MS/s during a recording goes on into the same files, unmarked); its gain
//    is the one the receiver had last been given when the last bank came.
//  - A request made while a recording is under way waits for it to end. Of several waiting, the last counts, and
//    seconds <= 0 takes back the one waiting.
//  - PREFIX.cs16 cannot be opened: the request is dropped (logged). PREFIX_b.cs16 cannot: path A alone. PREFIX.seq
//    cannot: none, and the .json does not name one.
//  - Path B is asked for (bank()'s path_b) only for the banks written to PREFIX_b.cs16: the radio unpacks it only
//    when something needs it.
//  - close() (the radio closing, and the destructor): a recording cut short keeps what was written, and its .json
//    says so: ...,"cut_short":true} (its gain the one of the last bank written). A request still waiting stays for
//    the next watch.
//
// progress() says how the recordings stand, for the app (Radio::recording_json, the Signal tab's IQ capture): the
// request waiting, the recording under way and how far it has got, and how the last one ended.
//
// request() and progress() are for any thread; the rest is the DSP thread's.
class Recording {
public:
  // What a bank's samples were taken with: the stream's rate, its hardware centre and the carrier's offset from that
  // (Hz), and the gain the receiver had last been given (dB).
  struct Stream {
    double fs, centre_hz, shift_hz, gain_db;
  };
  // Path B's samples of the bank in hand.
  using PathB = std::function<const std::vector<cf> &()>;
  // How a recording ended: whole; cut short by close() (what was written stays, its .json saying so); or never
  // begun, its PREFIX.cs16 not to be opened (nothing written).
  enum class End { None, Whole, Cut, Failed };
  // "none", "whole", "cut", "failed".
  static const char *name(End how);
  // The recordings by their prefixes: the one asked for, the one under way, the last to end.
  struct Progress {
    std::string waiting;             // the request waiting for a bank to take it up ("": none)
    std::string busy;                // the recording under way ("": none)
    double done_s = 0, total_s = 0;  // ... the seconds of it written, of those it will have
    std::string last;                // the last recording to end ("": none yet)
    End last_end = End::None;        // ... and how
  };

  Recording() = default;
  ~Recording() { close(); }
  Recording(const Recording &) = delete;
  Recording &operator=(const Recording &) = delete;

  // Save the next `seconds` of the watch as PREFIX.cs16 and the rest (prefix: a path without the extension).
  void request(double seconds, const std::string &prefix);
  // A watched bank: s, its stream; seq, its number in the stream; a, path A's samples.
  void bank(const Stream &s, uint32_t seq, const std::vector<cf> &a, const PathB &path_b);
  // A recording is under way or waiting for the next bank: bank() has something to do (a watch that keeps its samples
  // in another form only unpacks them for it then).
  bool wanted();
  // A recording under way ends here, cut short.
  void close();
  Progress progress();

private:
  bool begin(const Stream &s);
  void finish(End how);  // the files closed and the .json written: Whole or Cut
  void ended(End how);   // under _m

  std::mutex _m;  // the request, and what progress() reads but _done
  double _req_s = 0;
  std::string _req_prefix;
  // the recording under way
  FILE *_a = nullptr, *_b = nullptr;  // path A (PREFIX.cs16) and B (PREFIX_b.cs16)
  FILE *_seq = nullptr;               // PREFIX.seq
  size_t _bank = 0;                   // samples in its banks (the first one's)
  std::string _prefix;
  uint64_t _left = 0, _samples = 0;
  Stream _first{};      // the stream of its first bank
  double _gain_db = 0;  // the gain as of its last bank
  // for progress()
  std::atomic<uint64_t> _done{0};  // _samples, as of the last bank
  uint64_t _total = 0;             // the samples it will have
  bool _busy = false;
  std::string _last;
  End _last_end = End::None;
};

}  // namespace kp
