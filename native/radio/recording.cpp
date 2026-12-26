#include "recording.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>
#if defined(__linux__) && !defined(__EMSCRIPTEN__)
#include <fcntl.h>
#define KP_WRITE_BACK 1
#endif
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "capture_pack.h"
#include "crc32.h"
#include "log.h"
#include "thread_queue.h"

namespace kp {

namespace {
double now_s() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// Half of the memory the phone (or the computer) has free (/proc/meminfo's MemAvailable), kPackedMost at most;
// kPackedUnknown where it cannot be read.
size_t packed_budget() {
#ifdef _WIN32
  MEMORYSTATUSEX m{};
  m.dwLength = sizeof m;
  if (GlobalMemoryStatusEx(&m))
    return static_cast<size_t>(std::min<unsigned long long>(m.ullAvailPhys / 2, Recording::kPackedMost));
#endif
  FILE *f = std::fopen("/proc/meminfo", "r");
  if (!f) return Recording::kPackedUnknown;
  char line[128];
  unsigned long long kb = 0;
  while (std::fgets(line, sizeof line, f))
    if (std::sscanf(line, "MemAvailable: %llu kB", &kb) == 1) break;
  std::fclose(f);
  if (!kb) return Recording::kPackedUnknown;
  return static_cast<size_t>(std::min<unsigned long long>(kb * 1024 / 2, Recording::kPackedMost));
}

// A bank's words on the way to the packer: a bank's worth, n of them the stream's.
struct Raw {
  std::vector<uint64_t> words;
  size_t n = 0;
  uint32_t seq = 0;
};

// Packed banks on the way to the writer.
struct Chunk {
  std::unique_ptr<uint8_t[]> bytes;  // Recording::kChunkBytes
  size_t used = 0;
  std::vector<uint32_t> seqs;  // its banks' numbers
  uint64_t samples = 0;        // the stream's in them
};

// The .pk48 (`_pk`, wherever it is: Recording::request()) and PREFIX.seq, the writer's: chunks appended as they come,
// and what is written sent on to the storage and let go from Android's cache every kWriteBackBytes (write_back). Left
// to itself, the cache takes in all of a capture (2 GB for 10 s of a strong signal on an LG G7), and the phone has to
// reclaim it while the stream goes on.
class PackedFile {
public:
  ~PackedFile() { close(); }
  // The .pk48 into `pk` with its file header (its banks `bank` words long), and the .seq if it can be. False: `pk` is
  // no file.
  bool open(Recording::File pk, const std::string &prefix, size_t bank) {
    _pk = std::move(pk);
    if (!_pk) return false;
    std::setvbuf(_pk.get(), nullptr, _IOFBF, 1 << 20);
    uint8_t header[wsdr::pk48::kFileHeader];
    capture_header(header, bank);
    _failed = !write(header, sizeof header);
    _seq = std::fopen((prefix + ".seq").c_str(), "wb");
    _with_seq = _seq != nullptr;
    return true;
  }
  bool with_seq() const { return _with_seq; }  // (a .seq opened: it says so after close() too)
  uint64_t samples() const { return _samples; }  // the stream's written
  uint64_t bytes() const { return _bytes; }      // the .pk48's, and their CRC-32
  uint32_t crc() const { return _crc; }
  // False: not written, the write having failed now or before (logged once).
  bool append(const Chunk &c, const std::string &prefix) {
    if (!_failed && !write(c.bytes.get(), c.used)) {
      KP_LOGE("record: cannot write %s.pk48 (errno %d): the rest of it left out", prefix.c_str(), errno);
      _failed = true;
    }
    if (_failed) return false;
    _samples += c.samples;
    if (_seq && !c.seqs.empty()) std::fwrite(c.seqs.data(), 4, c.seqs.size(), _seq);
    if ((_since += c.used) >= Recording::kWriteBackBytes) write_back(), _since = 0;
    return true;
  }
  void close() {
    if (!_pk) return;
    if (!_failed) write_back(), settle(_freed_to, _sent_to);
    _pk.reset();
    if (_seq) std::fclose(_seq), _seq = nullptr;
  }

private:
  // All n bytes, counted once the file has them (none is left in stdio's buffer). False: not all of them (none counted).
  bool write(const uint8_t *p, size_t n) {
    if (std::fwrite(p, 1, n, _pk.get()) != n || std::fflush(_pk.get()) != 0) return false;
    _bytes += n;
    _crc = crc32(_crc, p, n);
    return true;
  }
  // The stretch written since the last call sent to the storage, and the one before it, waited for, let go.
  void write_back() {
#ifdef KP_WRITE_BACK
    const off_t at = ftello(_pk.get());
    if (at < 0) return;
    if (at > _sent_to) sync_file_range(fileno(_pk.get()), _sent_to, at - _sent_to, SYNC_FILE_RANGE_WRITE);
    settle(_freed_to, _sent_to);
    _freed_to = _sent_to, _sent_to = at;
#endif
  }
  // [from, to) of the .pk48 waited for on its way to the storage, and let go from the cache.
  void settle(int64_t from, int64_t to) {
#ifdef KP_WRITE_BACK
    if (to <= from) return;
    const int fd = fileno(_pk.get());
    sync_file_range(fd, from, to - from,
                    SYNC_FILE_RANGE_WAIT_BEFORE | SYNC_FILE_RANGE_WRITE | SYNC_FILE_RANGE_WAIT_AFTER);
    posix_fadvise(fd, from, to - from, POSIX_FADV_DONTNEED);
#else
    (void)from, (void)to;
#endif
  }

  Recording::File _pk;
  FILE *_seq = nullptr;
  bool _with_seq = false, _failed = false;
  uint64_t _samples = 0, _bytes = 0;
  uint32_t _crc = 0;
  size_t _since = 0;                    // bytes appended since the last write_back()
  int64_t _sent_to = 0, _freed_to = 0;  // the .pk48 sent to the storage, and let go of, to here
};

// The .json beside the .pk48 (recording.h), of what `out` has written.
void write_json(const std::string &prefix, const Recording::Stream &first, const PackedFile &out, double gain_db,
                size_t bank, uint64_t left_out, bool cut) {
  FILE *j = std::fopen((prefix + ".json").c_str(), "wb");  // (Windows would end its line with a CR too)
  if (!j) return;
  const std::string base = prefix.substr(prefix.find_last_of("/\\") + 1);
  std::fprintf(j, "{\"format\":\"pk48\",\"sample_rate\":%.0f,\"centre_hz\":%.0f,\"shift_hz\":%.0f,\"samples\":%llu,"
               "\"source\":\"fpvDROID watch\",\"gain_db\":%.0f,\"pk48\":\"%s.pk48\",\"pk48_bytes\":%llu,"
               "\"pk48_crc32\":%u,\"path\":\"ab\",\"dma\":4",
               first.fs, first.centre_hz, first.shift_hz, (unsigned long long)out.samples(), gain_db, base.c_str(),
               (unsigned long long)out.bytes(), out.crc());
  if (out.with_seq()) std::fprintf(j, ",\"seq\":\"%s.seq\"", base.c_str());
  std::fprintf(j, ",\"bank_samples\":%zu,\"left_out\":%llu", bank, (unsigned long long)left_out);
  if (cut) std::fprintf(j, ",\"cut_short\":true");
  std::fprintf(j, "}\n");
  std::fclose(j);
}
}  // namespace

// One recording, from the bank that takes its request up until its files are written: the DSP thread's banks queued
// (bank, end), packed on a thread of its own, written out on another. Its .pk48 that cannot be opened: it ends at
// once, Failed, with no threads.
class Recording::Take {
public:
  Take(Request r, const Stream &first, size_t bank, size_t raw_bytes, size_t packed_bytes)
      : prefix(std::move(r.prefix)), _first(first), _bank(bank), _total(static_cast<uint64_t>(r.seconds * first.fs)),
        _left(_total), _raw(raw_bytes / (8 * bank)), _raw_free(raw_bytes / (8 * bank) + 2),
        _packed(std::max<size_t>(3, packed_bytes / kChunkBytes) - 2) {
    if (!_out.open(r.into ? std::move(*r.into) : File(std::fopen((prefix + ".pk48").c_str(), "wb")), prefix, bank)) {
      KP_LOGE("record: cannot open %s.pk48", prefix.c_str());
      _how = End::Failed;
      _finished = true;
      return;
    }
    _taking = true;
    _packer = std::thread([this] { pack_loop(); });
    _writer = std::thread([this] { write_loop(); });
    KP_LOGI("record: %.1f s at %.0f MS/s -> %s.pk48%s, up to %zu MB packed held in memory", r.seconds, first.fs / 1e6,
            prefix.c_str(), r.into ? " in the file given" : "", packed_bytes >> 20);
  }
  ~Take() {
    if (_packer.joinable()) _packer.join();
    if (_writer.joinable()) _writer.join();
  }

  const std::string prefix;
  bool taking() const { return _taking; }  // the DSP thread's: its banks are being taken
  bool finished() const { return _finished; }  // its files written and closed (or never opened)

  // The DSP thread's: a bank's words onto the queue, or left out when it is full (the DSP thread never waits).
  void bank(const Stream &s, uint32_t seq, const uint8_t *words, size_t n) {
    const size_t ns = static_cast<size_t>(std::min<uint64_t>(std::min(n, _bank), _left));
    Raw r{_raw_free.take(), ns, seq};
    r.words.resize(_bank);
    std::memcpy(r.words.data(), words, 8 * ns);
    if (_raw.try_push(r)) {
      _queued.fetch_add(ns, std::memory_order_relaxed);
      _most_queued = std::max(_most_queued, _raw.size());
    } else {
      _left_out.fetch_add(1, std::memory_order_relaxed);
      _raw_free.give(std::move(r.words));
    }
    _left -= ns;
    _done.fetch_add(ns, std::memory_order_relaxed);
    _end_gain_db = s.gain_db;
    if (_left == 0) end(End::Whole);
  }
  // The DSP thread's: no more banks come. What it set before is the packer's and the writer's to read from here.
  void end(End how) {
    _taking = false;
    _ended_t = now_s();
    _how = how;
    _taken_all = true;
    _raw.wake();
  }

  // Under way: how far (recording.h); finished: the last one.
  void progress(Progress &p) const {
    if (_finished) {
      p.last = prefix, p.last_end = _how;
      return;
    }
    p.busy = prefix;
    p.done_s = static_cast<double>(_done.load(std::memory_order_relaxed)) / _first.fs;
    p.total_s = static_cast<double>(_total) / _first.fs;
    p.writing_out = _taken_all;
    const uint64_t queued = _queued.load(std::memory_order_relaxed);
    p.written = queued ? std::min(1.0, static_cast<double>(_written.load(std::memory_order_relaxed)) / queued) : 0;
  }

private:
  // The packer: the queued banks packed in turn into chunks for the writer, the buffers given back for the next
  // banks, until the DSP thread has ended the recording and the queue is empty. A chunk waits for room in the packed
  // budget (and meanwhile the queue fills, and the DSP thread leaves banks out).
  void pack_loop() {
    Chunk c = new_chunk();
    for (;;) {
      const bool last = _taken_all;  // (read first: every bank queued before it was set is popped below)
      Raw r;
      if (!_raw.pop(r, 100, _taken_all)) {
        if (last) break;
        continue;
      }
      if (c.used + wsdr::pk48::max_bytes(_bank) > kChunkBytes) {
        hand_on(std::move(c));
        c = new_chunk();
      }
      c.used += pack_bank(r.words.data(), r.n, _bank, c.bytes.get() + c.used);
      c.seqs.push_back(r.seq);
      c.samples += r.n;
      _raw_free.give(std::move(r.words));
    }
    hand_on(std::move(c));
    _packed_all = true;
    _packed.wake();
  }
  Chunk new_chunk() {
    Chunk c;
    c.bytes = _chunk_free.take();
    if (!c.bytes) c.bytes.reset(new uint8_t[kChunkBytes]);
    return c;
  }
  void hand_on(Chunk &&c) {
    _packed.push_waiting(std::move(c));
    _most_held = std::max(_most_held, _packed.size());
  }

  // The writer: the chunks written out in turn, as fast as the storage takes them, and their memory given back, until
  // the packer is done and none is left. A write that fails: the rest are left out. Then the .json, and it is done.
  void write_loop() {
    for (;;) {
      const bool last = _packed_all;  // (as in pack_loop)
      Chunk c;
      if (!_packed.pop(c, 100, _packed_all)) {
        if (last) break;
        continue;
      }
      if (!_out.append(c, prefix)) _left_out.fetch_add(c.seqs.size(), std::memory_order_relaxed);
      _written.fetch_add(c.samples, std::memory_order_relaxed);
      _chunk_free.give(std::move(c.bytes));
    }
    _out.close();
    const End how = _how;
    const uint64_t left_out = _left_out.load(std::memory_order_relaxed);
    write_json(prefix, _first, _out, _end_gain_db, _bank, left_out, how == End::Cut);
    KP_LOGI("record: %s, %llu samples -> %s.pk48, %llu banks left out; written out %.1f s after the stream part ended "
            "(queued at most %zu banks and %zu MB packed)", how == End::Cut ? "cut short" : "done",
            (unsigned long long)_out.samples(), prefix.c_str(), (unsigned long long)left_out, now_s() - _ended_t,
            _most_queued, (_most_held * kChunkBytes) >> 20);
    _finished = true;
  }

  const Stream _first;  // the stream of its first bank
  const size_t _bank;   // samples in its banks (the first one's)
  const uint64_t _total;  // the samples it will have
  // the DSP thread's (the packer's and the writer's to read once end() has set _taken_all)
  bool _taking = false;
  uint64_t _left;
  double _end_gain_db = 0;  // the gain as of the last bank taken
  double _ended_t = 0;      // when the DSP thread ended it (steady clock, s), for the log
  size_t _most_queued = 0;  // the most banks queued at once, for the log
  std::atomic<End> _how{End::None};
  std::atomic<bool> _taken_all{false};
  // the DSP thread to the packer, and the packer to the writer (the packer's _most_held: the writer's to read once
  // _packed_all is set)
  ThreadQueue<Raw> _raw;
  Pool<std::vector<uint64_t>> _raw_free;
  ThreadQueue<Chunk> _packed;  // with the chunk being written and the one being packed: the packed budget
  Pool<std::unique_ptr<uint8_t[]>> _chunk_free{2};
  size_t _most_held = 0;
  std::atomic<bool> _packed_all{false};
  PackedFile _out;  // the writer's
  // for progress()
  std::atomic<uint64_t> _done{0};      // samples taken
  std::atomic<uint64_t> _queued{0};    // ... of them queued for the packer
  std::atomic<uint64_t> _written{0};   // ... of those written out (or given up, a write having failed)
  std::atomic<uint64_t> _left_out{0};  // banks left out (by the writer too, after a failed write)
  std::atomic<bool> _finished{false};
  std::thread _packer, _writer;
};

Recording::Recording(size_t raw_bytes, size_t packed_bytes) : _raw_bytes(raw_bytes), _packed_bytes(packed_bytes) {}

Recording::~Recording() { close(); }  // (and _take waits for its threads)

const char *Recording::name(End how) {
  switch (how) {
    case End::Whole: return "whole";
    case End::Cut: return "cut";
    case End::Failed: return "failed";
    case End::None: break;
  }
  return "none";
}

void Recording::request(double seconds, const std::string &prefix, std::optional<File> into) {
  Request r{seconds, prefix, std::move(into)};
  std::lock_guard<std::mutex> l(_m);
  std::swap(_req, r);  // (the one before it, and its file, let go after the lock)
}

void Recording::bank(const Stream &s, uint32_t seq, const uint8_t *words, size_t n) {
  if ((_take && _take->taking()) || begin(s, n)) _take->bank(s, seq, words, n);
}

void Recording::close() {
  if (_take && _take->taking()) _take->end(End::Cut);
}

// Takes up a request made with request(), once the last recording is finished, its banks `bank` words long (the first
// bank's). False: there is none, the last is still being written, or its file cannot be opened. Under the lock, so
// that progress() never finds the request gone and its recording not yet under way.
bool Recording::begin(const Stream &s, size_t bank) {
  std::unique_ptr<Take> before;  // (let go after the lock: its threads are done, or never were)
  std::lock_guard<std::mutex> l(_m);
  if (_req.seconds <= 0 || (_take && !_take->finished())) return false;
  if (_take) {
    _take->progress(_before);
    before = std::move(_take);
  }
  _take = std::make_unique<Take>(std::exchange(_req, {}), s, bank, _raw_bytes,
                                 _packed_bytes ? _packed_bytes : packed_budget());
  return _take->taking();
}

Recording::Progress Recording::progress() {
  std::lock_guard<std::mutex> l(_m);
  Progress p = _before;
  if (_req.seconds > 0) p.waiting = _req.prefix;
  if (_take) _take->progress(p);
  return p;
}

}  // namespace kp
