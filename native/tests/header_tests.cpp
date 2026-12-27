// header.h: the frame header of a reply. The expected values are of headers that agreed bit for bit with recorded ones
// (2026-12-24); the recordings themselves are not in the repository.
#include <cstdint>
#include <cstdio>

#include "../fpvos/header.h"

static int failures = 0;

static uint32_t hash(const std::vector<uint8_t> &bits) {
  uint32_t x = 2166136261u;
  for (uint8_t b : bits) x = (x ^ b) * 16777619u;
  return x;
}
static void check(uint32_t got, uint32_t want, const char *what) {
  if (got != want) failures++, std::printf("FAIL %s: %08x, expected %08x\n", what, got, want);
}

int main() {
  using namespace kp::header;
  check(hash(bits(0, none())), 0xff61dfa8u, "no message");
  check(hash(bits(3, rate(3, true))), 0x049df21cu, "ask MCS 3");
  check(hash(bits(15, rate(6, false))), 0x254c5873u, "MCS 6 asked");
  check(rate(0, false)[0], 0x1e, "checksum");
  check(rate(10, false)[0], 0x11, "checksum, MCS 10");
  std::printf("header_tests: %d failures\n", failures);
  return failures != 0;
}
