// fpvDROID radio: CRC-32 as a .zip has it (zlib's crc32), for the IQ capture that the recorder writes straight into
// its zip (recording.h): counted by the writer as it goes, since nothing reads those gigabytes again.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#if defined(__aarch64__) && defined(__clang__) && defined(__linux__)
#include <asm/hwcap.h>
#include <sys/auxv.h>
#define KP_CRC32_ARM 1
#endif

namespace kp {

namespace crc32_detail {
// kTable[k][b]: byte b's share of the CRC, k bytes before the end of the eight taken at once.
constexpr std::array<std::array<uint32_t, 256>, 8> make_table() {
  std::array<std::array<uint32_t, 256>, 8> t{};
  for (uint32_t b = 0; b < 256; b++) {
    uint32_t c = b;
    for (int i = 0; i < 8; i++) c = c & 1 ? c >> 1 ^ 0xEDB88320u : c >> 1;
    t[0][b] = c;
  }
  for (size_t k = 1; k < 8; k++)
    for (size_t b = 0; b < 256; b++) t[k][b] = t[k - 1][b] >> 8 ^ t[0][t[k - 1][b] & 255];
  return t;
}
inline constexpr auto kTable = make_table();

// c: the CRC's register (the CRC's complement); little-endian, as every machine this runs on is.
inline uint32_t by_table(uint32_t c, const uint8_t *p, size_t n) {
  for (; n >= 8; p += 8, n -= 8) {
    uint64_t v;
    std::memcpy(&v, p, 8);
    v ^= c;
    c = 0;
    for (size_t k = 0; k < 8; k++) c ^= kTable[7 - k][v >> (8 * k) & 255];
  }
  for (; n; p++, n--) c = c >> 8 ^ kTable[0][(c ^ *p) & 255];
  return c;
}

#ifdef KP_CRC32_ARM
__attribute__((target("crc"))) inline uint32_t by_arm(uint32_t c, const uint8_t *p, size_t n) {
  for (; n >= 8; p += 8, n -= 8) {
    uint64_t v;
    std::memcpy(&v, p, 8);
    c = __builtin_arm_crc32d(c, v);
  }
  for (; n; p++, n--) c = __builtin_arm_crc32b(c, *p);
  return c;
}
#endif
}  // namespace crc32_detail

// The CRC-32 of what `crc` is that of (0: nothing yet) with the n bytes at `bytes` after it.
inline uint32_t crc32(uint32_t crc, const void *bytes, size_t n) {
  const auto *p = static_cast<const uint8_t *>(bytes);
#ifdef KP_CRC32_ARM
  static const bool arm = getauxval(AT_HWCAP) & HWCAP_CRC32;
  if (arm) return ~crc32_detail::by_arm(~crc, p, n);
#endif
  return ~crc32_detail::by_table(~crc, p, n);
}

}  // namespace kp
