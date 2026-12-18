#include "recording.h"

#include <algorithm>

#include "log.h"

namespace kp {

namespace {
// Samples as int16 pairs, LA value << 4, as wsdr_probe writes .cs16.
void write_cs16(FILE *f, const std::vector<cf> &iq, size_t ns, std::vector<int16_t> &buf) {
  buf.resize(2 * ns);
  for (size_t i = 0; i < ns; i++) {
    buf[2 * i] = static_cast<int16_t>(static_cast<int>(iq[i].real()) * 16);
    buf[2 * i + 1] = static_cast<int16_t>(static_cast<int>(iq[i].imag()) * 16);
  }
  std::fwrite(buf.data(), 4, ns, f);
}
}  // namespace

void Recording::request(double seconds, const std::string &prefix) {
  std::lock_guard<std::mutex> l(_m);
  _req_s = seconds;
  _req_prefix = prefix;
}

void Recording::bank(const Stream &s, uint32_t seq, const std::vector<cf> &a, const PathB &path_b) {
  if (!_a && !begin(s)) return;
  if (!_bank) _bank = a.size();
  const size_t ns = std::min<uint64_t>(a.size(), _left);
  std::vector<int16_t> buf;
  write_cs16(_a, a, ns, buf);
  if (_seq) std::fwrite(&seq, 4, 1, _seq);
  if (_b) write_cs16(_b, path_b(), ns, buf);
  _left -= ns;
  _samples += ns;
  _gain_db = s.gain_db;
  _done.store(_samples, std::memory_order_relaxed);
  if (_left == 0) finish(End::Whole);
}

bool Recording::wanted() {
  if (_a) return true;
  std::lock_guard<std::mutex> l(_m);
  return _req_s > 0;
}

void Recording::close() {
  if (_a) finish(End::Cut);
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
    p.done_s = static_cast<double>(_done.load(std::memory_order_relaxed)) / _first.fs;
    p.total_s = static_cast<double>(_total) / _first.fs;
  }
  p.last = _last;
  p.last_end = _last_end;
  return p;
}

void Recording::ended(End how) {
  _busy = false;
  _last = _prefix;
  _last_end = how;
}

// Takes up a request made with request(). False: there is none, or its file cannot be written. Under the lock
// throughout, so that progress() never finds the request gone and its recording not yet under way.
bool Recording::begin(const Stream &s) {
  std::lock_guard<std::mutex> l(_m);
  const double secs = _req_s;
  if (secs <= 0) return false;
  _req_s = 0;
  _prefix = _req_prefix;
  _a = std::fopen((_prefix + ".cs16").c_str(), "wb");
  if (!_a) {
    KP_LOGE("record: cannot open %s.cs16", _prefix.c_str());
    ended(End::Failed);
    return false;
  }
  std::setvbuf(_a, nullptr, _IOFBF, 1 << 20);
  _b = std::fopen((_prefix + "_b.cs16").c_str(), "wb");
  if (_b) std::setvbuf(_b, nullptr, _IOFBF, 1 << 20);
  _seq = std::fopen((_prefix + ".seq").c_str(), "wb");
  _left = _total = static_cast<uint64_t>(secs * s.fs);
  _samples = 0, _bank = 0;
  _done.store(0, std::memory_order_relaxed);
  _first = s;
  _busy = true;
  KP_LOGI("record: %.1f s at %.0f MS/s -> %s.cs16", secs, s.fs / 1e6, _prefix.c_str());
  return true;
}

// Closes the files and writes PREFIX.json beside them: how = Whole, or Cut (close()).
void Recording::finish(End how) {
  std::fclose(_a);
  _a = nullptr;
  const bool with_b = _b != nullptr, with_seq = _seq != nullptr;
  if (_seq) std::fclose(_seq), _seq = nullptr;
  if (_b) std::fclose(_b), _b = nullptr;
  const std::string base = _prefix.substr(_prefix.find_last_of("/\\") + 1);
  if (FILE *j = std::fopen((_prefix + ".json").c_str(), "w")) {
    std::fprintf(j, "{\"format\":\"cs16\",\"sample_rate\":%.0f,\"centre_hz\":%.0f,\"shift_hz\":%.0f,\"samples\":%llu,"
                 "\"source\":\"fpvDROID watch\",\"gain_db\":%.0f", _first.fs, _first.centre_hz, _first.shift_hz,
                 (unsigned long long)_samples, _gain_db);
    if (with_b) std::fprintf(j, ",\"path_b\":\"%s_b.cs16\"", base.c_str());  // beside it, as Play RX writes it
    if (with_seq) std::fprintf(j, ",\"seq\":\"%s.seq\"", base.c_str());
    std::fprintf(j, ",\"bank_samples\":%zu", _bank);
    if (how == End::Cut) std::fprintf(j, ",\"cut_short\":true");
    std::fprintf(j, "}\n");
    std::fclose(j);
  }
  KP_LOGI("record: %s, %llu samples -> %s.cs16", how == End::Cut ? "cut short" : "done", (unsigned long long)_samples,
          _prefix.c_str());
  std::lock_guard<std::mutex> l(_m);
  ended(how);
}

}  // namespace kp
