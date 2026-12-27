// SPDX-License-Identifier: GPL-2.0-or-later
//
// A study of an uneven picture: with FPVOS_TRACE naming a folder, trace.log takes a line for every picture, damaged
// picture and 20 MHz half-burst (ms since the start first), and 3 s of the adapter's samples are kept, from 5 s after
// 20 MHz is first heard (a.cs16, b.cs16: I and Q, 16 bits; centre.txt). Without it, nothing. By one thread only.
#pragma once
#include <chrono>
#include <complex>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <utility>
#include <vector>

struct Trace {
  Trace() {
    const char *e = std::getenv("FPVOS_TRACE");
    if (e) _dir = std::string(e) + "/", _log = std::fopen((_dir + "trace.log").c_str(), "w");
  }
  ~Trace() {
    if (_write.joinable()) _write.join();
    if (_log) std::fclose(_log);
  }
  Trace(const Trace &) = delete;

  void line(const char *format, ...) {
    if (!_log) return;
    std::fprintf(_log, "%.3f ", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - _start).count());
    va_list args;
    va_start(args, format);
    std::vfprintf(_log, format, args);
    va_end(args);
    std::fputc('\n', _log);
  }

  void samples(const std::complex<float> *a, const std::complex<float> *b, size_t n, double centre_hz, bool heard) {
    if (!_log || _done) return;
    const auto now = std::chrono::steady_clock::now();
    if (heard && _heard == std::chrono::steady_clock::time_point{}) _heard = now;
    if (_heard == std::chrono::steady_clock::time_point{} || now - _heard < std::chrono::seconds(5)) return;
    if (_a.empty()) _a.reserve(2 * kKeep), _b.reserve(2 * kKeep);
    line("samples %zu %zu", _a.size() / 2, n);  // (where each chunk lies, to see any that are missing)
    for (size_t i = 0; i < n && _a.size() < 2 * kKeep; i++) {  // (the app's samples are sixteenths: nothing is lost)
      _a.push_back(int16_t(a[i].real() / 16)), _a.push_back(int16_t(a[i].imag() / 16));
      _b.push_back(int16_t(b[i].real() / 16)), _b.push_back(int16_t(b[i].imag() / 16));
    }
    if (_a.size() < 2 * kKeep) return;
    _done = true;
    _write = std::thread([dir = _dir, a = std::move(_a), b = std::move(_b), centre_hz] {
      const std::pair<const char *, const std::vector<int16_t> *> files[] = {{"a.cs16", &a}, {"b.cs16", &b}};
      for (const auto &[name, x] : files)
        if (std::FILE *f = std::fopen((dir + name).c_str(), "wb")) std::fwrite(x->data(), 2, x->size(), f), std::fclose(f);
      if (std::FILE *f = std::fopen((dir + "centre.txt").c_str(), "w")) std::fprintf(f, "%.0f\n", centre_hz), std::fclose(f);
    });
  }

private:
  static constexpr size_t kKeep = 60000000;  // 3 s at 20 MS/s
  std::chrono::steady_clock::time_point _start = std::chrono::steady_clock::now(), _heard{};
  std::string _dir;
  std::FILE *_log = nullptr;
  std::vector<int16_t> _a, _b;
  std::thread _write;
  bool _done = false;
};
