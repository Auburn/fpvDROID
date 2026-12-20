#include "recording.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#if defined(__linux__) && !defined(__EMSCRIPTEN__)
#include <fcntl.h>
#define KP_WRITE_BACK 1
#endif

#include "capture_pack.h"
#include "log.h"

namespace kp {

namespace {
double now_s() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// Half of the memory the phone has free (/proc/meminfo's MemAvailable), kPackedMost at most; kPackedUnknown where it
// cannot be read.
size_t packed_budget() {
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
}  // namespace

void Recording::request(double seconds, const std::string &prefix) {
  std::lock_guard<std::mutex> l(_m);
  _req_s = seconds;
  _req_prefix = prefix;
}

// The words copied onto the queue, or the bank left out when the queue is full: the DSP thread never waits for the
// packer.
void Recording::bank(const Stream &s, uint32_t seq, const uint8_t *words, size_t n) {
  if (!_taking && !begin(s, n)) return;
  const size_t ns = static_cast<size_t>(std::min<uint64_t>(std::min(n, _bank), _left));
  std::vector<uint64_t> buf;
  bool room = false;
  {
    std::lock_guard<std::mutex> l(_qm);
    if (!_free.empty()) {
      buf = std::move(_free.back());
      _free.pop_back();
      room = true;
    } else if ((_held + 1) * 8 * _bank <= _raw_bytes) {
      _held++;  // (a new one: taken outside the lock)
      room = true;
    }
  }
  if (room) {
    buf.resize(_bank);
    std::memcpy(buf.data(), words, 8 * ns);
    std::lock_guard<std::mutex> l(_qm);
    _q.push_back(Queued{std::move(buf), ns, seq});
    _most_queued = std::max(_most_queued, _q.size());
    _qcv.notify_one();
  } else {
    _left_out.fetch_add(1, std::memory_order_relaxed);
  }
  _left -= ns;
  _done.fetch_add(ns, std::memory_order_relaxed);
  _end_gain_db = s.gain_db;  // (the writer reads it once end() has said the recording is over)
  if (_left == 0) end(End::Whole);
}

void Recording::close() {
  if (_taking) end(End::Cut);
}

void Recording::join() {
  if (_packer.joinable()) _packer.join();
  if (_writer.joinable()) _writer.join();
}

const char *Recording::name(End how) {
  switch (how) {
    case End::Whole: return "whole";
    case End::Cut: return "cut";
    case End::Failed: return "failed";
    case End::None: break;
  }
  return "none";
}

Recording::Progress Recording::progress() {
  std::lock_guard<std::mutex> l(_m);
  Progress p;
  if (_req_s > 0) p.waiting = _req_prefix;
  if (_busy) {
    p.busy = _prefix;
    const uint64_t done = _done.load(std::memory_order_relaxed);
    p.done_s = static_cast<double>(done) / _first.fs;
    p.total_s = static_cast<double>(_total) / _first.fs;
    const uint64_t taken = done - std::min(done, _left_out.load(std::memory_order_relaxed) * _bank);
    p.written = taken ? std::min(1.0, static_cast<double>(_written.load(std::memory_order_relaxed)) / taken) : 0;
  }
  p.last = _last;
  p.last_end = _last_end;
  p.left_out = _left_out.load(std::memory_order_relaxed);
  return p;
}

void Recording::ended(End how) {
  _busy = false;
  _last = _prefix;
  _last_end = how;
}

// Takes up a request made with request(), once the last recording's file is written, with the .pk48's file header:
// its banks are `bank` words long, the first bank's. False: there is none, the last is still being written, or its
// file cannot be opened. Under the lock throughout, so that progress() never finds the request gone and its recording
// not yet under way.
bool Recording::begin(const Stream &s, size_t bank) {
  std::lock_guard<std::mutex> l(_m);
  const double secs = _req_s;
  if (secs <= 0 || _busy) return false;
  join();  // (done: the writer has said so, and it waits for the packer)
  _req_s = 0;
  _prefix = _req_prefix;
  _pk = std::fopen((_prefix + ".pk48").c_str(), "wb");
  if (!_pk) {
    KP_LOGE("record: cannot open %s.pk48", _prefix.c_str());
    ended(End::Failed);
    return false;
  }
  std::setvbuf(_pk, nullptr, _IOFBF, 1 << 20);
  uint8_t header[wsdr::pk48::kFileHeader];
  capture_header(header, bank);
  _write_failed = std::fwrite(header, 1, sizeof header, _pk) != sizeof header;
  _seq = std::fopen((_prefix + ".seq").c_str(), "wb");
  _left = _total = static_cast<uint64_t>(secs * s.fs);
  _bank = bank, _samples = 0;
  _done.store(0, std::memory_order_relaxed);
  _written.store(0, std::memory_order_relaxed);
  _left_out.store(0, std::memory_order_relaxed);
  _first = s;
  const size_t budget = _packed_asked ? _packed_asked : packed_budget();
  {
    std::lock_guard<std::mutex> q(_qm);
    _end = End::None;
    _most_queued = 0;
  }
  {
    std::lock_guard<std::mutex> c(_cm);
    _chunks_most = std::max<size_t>(2, budget / kChunkBytes);
    _chunks_held = _most_held = 0;
    _packed_all = false;
  }
  _busy = _taking = true;
  _packer = std::thread([this] { pack_loop(); });
  _writer = std::thread([this] { write_loop(); });
  KP_LOGI("record: %.1f s at %.0f MS/s -> %s.pk48, up to %zu MB packed held in memory", secs, s.fs / 1e6,
          _prefix.c_str(), (_chunks_most * kChunkBytes) >> 20);
  return true;
}

void Recording::end(End how) {
  _taking = false;
  _ended_t = now_s();
  std::lock_guard<std::mutex> l(_qm);
  _end = how;
  _qcv.notify_one();
}

// A fresh chunk into c, once there is room in the packed budget: until then the packer waits (and the DSP thread,
// its queue full, leaves banks out).
void Recording::new_chunk(Chunk &c) {
  {
    std::unique_lock<std::mutex> l(_cm);
    _ccv.wait(l, [&] { return _chunks_held < _chunks_most; });
    _chunks_held++;
    _most_held = std::max(_most_held, _chunks_held);
  }
  c.bytes.reset(new uint8_t[kChunkBytes]);
  c.used = 0, c.samples = 0;
  c.seqs.clear();
}

void Recording::hand_on(Chunk &c) {
  std::lock_guard<std::mutex> l(_cm);
  _chunks.push_back(std::move(c));
  _ccv.notify_all();
}

// The packer thread: the queued banks packed in turn into chunks for the writer, the buffers given back for the next
// banks, until the DSP thread has ended the recording and the queue is empty.
void Recording::pack_loop() {
  Chunk c;
  new_chunk(c);
  for (;;) {
    Queued b;
    {
      std::unique_lock<std::mutex> l(_qm);
      _qcv.wait(l, [&] { return !_q.empty() || _end != End::None; });
      if (_q.empty()) break;
      b = std::move(_q.front());
      _q.pop_front();
    }
    const size_t bank = b.words.size();
    if (c.used + wsdr::pk48::max_bytes(bank) > kChunkBytes) {
      hand_on(c);
      new_chunk(c);
    }
    c.used += pack_bank(b.words.data(), b.n, bank, c.bytes.get() + c.used);
    c.seqs.push_back(b.seq);
    c.samples += b.n;
    std::lock_guard<std::mutex> l(_qm);
    _free.push_back(std::move(b.words));
  }
  hand_on(c);
  {
    std::lock_guard<std::mutex> l(_qm);
    _free.clear();
    _free.shrink_to_fit();
    _held = 0;
  }
  std::lock_guard<std::mutex> l(_cm);
  _packed_all = true;
  _ccv.notify_all();
}

// What the writer has written, on its way to the storage and out of Android's cache: every kWriteBackBytes, the stretch
// just written is sent to the storage, and the one before it, waited for, let go from the cache. Left to itself, the
// cache takes in all of a capture (2 GB for 10 s of a strong signal on an LG G7), and the phone has to reclaim it
// while the stream goes on.
void Recording::write_back(bool last) {
#ifdef KP_WRITE_BACK
  if (std::fflush(_pk) != 0) return;
  const int fd = fileno(_pk);
  const off_t at = ftello(_pk);
  if (at < 0) return;
  if (at > _sent_to) sync_file_range(fd, _sent_to, at - _sent_to, SYNC_FILE_RANGE_WRITE);
  if (_sent_to > _freed_to) {
    sync_file_range(fd, _freed_to, _sent_to - _freed_to,
                    SYNC_FILE_RANGE_WAIT_BEFORE | SYNC_FILE_RANGE_WRITE | SYNC_FILE_RANGE_WAIT_AFTER);
    posix_fadvise(fd, _freed_to, _sent_to - _freed_to, POSIX_FADV_DONTNEED);
    _freed_to = _sent_to;
  }
  _sent_to = at;
  if (last && at > _freed_to) {
    sync_file_range(fd, _freed_to, at - _freed_to,
                    SYNC_FILE_RANGE_WAIT_BEFORE | SYNC_FILE_RANGE_WRITE | SYNC_FILE_RANGE_WAIT_AFTER);
    posix_fadvise(fd, _freed_to, at - _freed_to, POSIX_FADV_DONTNEED);
  }
#else
  (void)last;
#endif
}

// The writer thread: the chunks written out in turn, as fast as the storage takes them, and their memory given back,
// until the packer is done and none is left. A write that fails: the rest are left out.
void Recording::write_loop() {
  int64_t since = 0;  // bytes written since the last write_back()
  _sent_to = _freed_to = 0;
  for (;;) {
    Chunk c;
    {
      std::unique_lock<std::mutex> l(_cm);
      _ccv.wait(l, [&] { return !_chunks.empty() || _packed_all; });
      if (_chunks.empty()) break;
      c = std::move(_chunks.front());
      _chunks.pop_front();
    }
    if (!_write_failed && std::fwrite(c.bytes.get(), 1, c.used, _pk) == c.used) {
      _samples += c.samples;
      if (_seq) std::fwrite(c.seqs.data(), 4, c.seqs.size(), _seq);
      since += static_cast<int64_t>(c.used);
      if (since >= static_cast<int64_t>(kWriteBackBytes)) write_back(false), since = 0;
    } else {
      if (!_write_failed) KP_LOGE("record: cannot write %s.pk48: the rest of it left out", _prefix.c_str());
      _write_failed = true;
      _left_out.fetch_add(c.seqs.size(), std::memory_order_relaxed);
    }
    _written.fetch_add(c.samples, std::memory_order_relaxed);
    c.bytes.reset();
    std::lock_guard<std::mutex> l(_cm);
    _chunks_held--;
    _ccv.notify_all();
  }
  finish();
}

// Closes the files and writes PREFIX.json beside them.
void Recording::finish() {
  End how;
  double gain_db;
  size_t most_queued, most_held;
  {
    std::lock_guard<std::mutex> l(_qm);
    how = _end, gain_db = _end_gain_db, most_queued = _most_queued;
  }
  {
    std::lock_guard<std::mutex> l(_cm);
    most_held = _most_held;
  }
  if (!_write_failed) write_back(true);
  std::fclose(_pk);
  _pk = nullptr;
  const double after_s = now_s() - _ended_t;
  const bool with_seq = _seq != nullptr;
  if (_seq) std::fclose(_seq), _seq = nullptr;
  const uint64_t left_out = _left_out.load(std::memory_order_relaxed);
  const std::string base = _prefix.substr(_prefix.find_last_of("/\\") + 1);
  if (FILE *j = std::fopen((_prefix + ".json").c_str(), "w")) {
    std::fprintf(j, "{\"format\":\"pk48\",\"sample_rate\":%.0f,\"centre_hz\":%.0f,\"shift_hz\":%.0f,\"samples\":%llu,"
                 "\"source\":\"fpvDROID watch\",\"gain_db\":%.0f,\"pk48\":\"%s.pk48\",\"path\":\"ab\",\"dma\":4",
                 _first.fs, _first.centre_hz, _first.shift_hz, (unsigned long long)_samples, gain_db, base.c_str());
    if (with_seq) std::fprintf(j, ",\"seq\":\"%s.seq\"", base.c_str());
    std::fprintf(j, ",\"bank_samples\":%zu,\"left_out\":%llu", _bank, (unsigned long long)left_out);
    if (how == End::Cut) std::fprintf(j, ",\"cut_short\":true");
    std::fprintf(j, "}\n");
    std::fclose(j);
  }
  KP_LOGI("record: %s, %llu samples -> %s.pk48, %llu banks left out; written out %.1f s after the stream part ended "
          "(queued at most %zu banks, held at most %zu MB packed)", how == End::Cut ? "cut short" : "done",
          (unsigned long long)_samples, _prefix.c_str(), (unsigned long long)left_out, after_s, most_queued,
          (most_held * kChunkBytes) >> 20);
  std::lock_guard<std::mutex> l(_m);
  ended(how);
}

}  // namespace kp
