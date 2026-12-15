// A recording through the app's own HDZero path (radio/hdz_watch.cpp: its threads, queues, strips and lost-bank filler).
//   hdz_apprun PREFIX OUT.rgbx [speed]     OUT: every whole 960x720 picture as the screen would have had it
// PREFIX.seq (one bank number a bank) puts the lost banks back where they were; without it the banks count up.
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include <cstdarg>
#include <cstdlib>

#include "hdz_watch.h"
#include "log.h"

namespace kp {
void logf(LogLevel, const char *fmt, ...) {
  va_list a;
  va_start(a, fmt);
  std::vfprintf(stderr, fmt, a);
  va_end(a);
  std::fputc('\n', stderr);
}
}  // namespace kp

int main(int argc, char **argv) {
  if (argc < 3) return 1;
  const std::string p = argv[1];
  const double speed = argc > 3 ? std::atof(argv[3]) : 1.0;
  FILE *a = std::fopen((p + ".cs16").c_str(), "rb"), *b = std::fopen((p + "_b.cs16").c_str(), "rb");
  FILE *sq = std::fopen((p + ".seq").c_str(), "rb"), *out = std::fopen(argv[2], "wb");
  if (!a || !out) return 2;
  kp::HdzWatch::Settings set;
  set.strips = true;
  set.hide = true;
  uint64_t pictures = 0, unfinished = 0;
  int drawn = 0;  // lines of the picture under way
  std::vector<uint8_t> screen;
  uint64_t noisy = 0, seen = 0;
  // noise: the share of 32 x 30 tiles of the upper 704 lines whose green moves > 40 a pixel on average
  const auto judge = [&] {
    int rough = 0;
    for (int ty = 0; ty < 22; ty++)
      for (int tx = 0; tx < 30; tx++) {
        long sum = 0;
        for (int y = 32 * ty; y < 32 * ty + 32; y++) {
          const uint8_t *g = screen.data() + (size_t(y) * 960 + 32 * tx) * 4 + 1;
          for (int x = 0; x < 31; x++) sum += std::abs(int(g[4 * (x + 1)]) - int(g[4 * x]));
        }
        rough += sum > 40L * 32 * 32;
      }
    const double share = 100.0 * rough / (22 * 30);
    if (share > 12) {
      if (noisy < 40) std::printf("noisy picture %llu: %.0f%%\n", (unsigned long long)seen, share), std::fprintf(stderr, "T NOISY %llu\n", (unsigned long long)seen);
      if (noisy < 12) std::fwrite(screen.data(), 1, screen.size(), out);
      noisy++;
    }
    seen++;
  };
  kp::HdzWatch::Setup setup{0.0, b ? kp::Diversity::Combine : kp::Diversity::Off, false};
  {
    kp::HdzWatch watch(setup, set, [&](const auto &f) {
      const size_t line = size_t(f.width) * 4;
      screen.resize(line * f.height);
      if (drawn && f.y0 < drawn) judge(), pictures++, unfinished++, drawn = 0;
      std::memcpy(screen.data() + f.y0 * line, f.data + f.y0 * line, size_t(f.y1 - f.y0) * line);
      drawn = f.y1;
      if (f.finished()) judge(), pictures++, drawn = 0;
    });
    constexpr size_t N = 8192;  // pairs a bank
    const auto map = [](const std::string &path, size_t &len) -> const int16_t * {
      const int fd = open(path.c_str(), O_RDONLY);
      if (fd < 0) return nullptr;
      struct stat st;
      fstat(fd, &st);
      len = size_t(st.st_size);
      void *m = mmap(nullptr, len, PROT_READ, MAP_PRIVATE | MAP_POPULATE, fd, 0);
      close(fd);
      return m == MAP_FAILED ? nullptr : static_cast<const int16_t *>(m);
    };
    size_t la = 0, lb = 0;
    const int16_t *const ma = map(p + ".cs16", la), *const mb = b ? map(p + "_b.cs16", lb) : nullptr;
    std::vector<uint8_t> words(8 * N);
    uint32_t seq = 0, first = 0, last = 0, gaps = 0;
    const auto t0 = std::chrono::steady_clock::now();
    for (uint64_t n = 0; (n + 1) * N * 4 <= la && (!mb || (n + 1) * N * 4 <= lb); n++) {
      const int16_t *const ia = ma + n * 2 * N, *const ib = mb ? mb + n * 2 * N : nullptr;
      for (size_t i = 0; i < N; i++) {
        uint64_t w = (uint64_t(ia[2 * i] / 16) & 0xFFF) | ((uint64_t(ia[2 * i + 1] / 16) & 0xFFF) << 12);
        if (ib) w |= ((uint64_t(ib[2 * i] / 16) & 0xFFF) << 24) | ((uint64_t(ib[2 * i + 1] / 16) & 0xFFF) << 36);
        std::memcpy(words.data() + 8 * i, &w, 8);
      }
      if (!sq || std::fread(&seq, 4, 1, sq) != 1) seq = uint32_t(n);
      if (n == 0) first = seq;
      else gaps += seq - last - 1;
      last = seq;
      // as the adapter would hand them over: a bank every 204.8 us (over `speed`)
      std::this_thread::sleep_until(t0 + std::chrono::duration<double>((seq - first) * 204.8e-6 / speed));
      watch.bank(words, (seq - first) * 204.8e-6, seq);
      if (std::getenv("HDZ_TRACE"))  // one bank at a time, so that the log is in order
        for (int quiet = 0; quiet < 3;) {
          const auto q = watch.queued();
          quiet = q.blocks || q.batches || q.frames ? 0 : quiet + 1;
          std::this_thread::sleep_for(std::chrono::microseconds(60));
        }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    const auto s = watch.status();
    std::printf("%s\n", s.log().c_str());
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    std::printf("noisy %llu, ", (unsigned long long)noisy);
    std::printf("unfinished %llu, front-end frames %llu gave-up %llu, pictures %llu, lost banks in recording %u, dropped front end %llu equalize %llu decode %llu\n",
                (unsigned long long)unfinished, (unsigned long long)s.fe.frames, (unsigned long long)s.fe.dropped, (unsigned long long)pictures, gaps, (unsigned long long)s.dropped_fe, (unsigned long long)s.dropped_eq,
                (unsigned long long)s.dropped_decode);
  }
  std::fclose(out);
}
