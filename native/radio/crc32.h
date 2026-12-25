// fpvDROID radio: CRC-32 as a .zip has it (zlib's crc32), for the IQ capture that the recorder writes straight into
// its zip (recording.h): counted by the writer as it goes, since nothing reads those gigabytes again.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#if defined(__aarch64__) && defined(__clang__) && defined(__linux__)
#include <asm/hwcap.h>
#include <sys/auxv.h>

#include <cstring>
#define KP_CRC32_ARM 1
#endif

namespace kp {

namespace crc32_detail {
constexpr std::array<uint32_t, 256> make_table() {
  std::array<uint32_t, 256> t{};
  for (uint32_t b = 0; b < 256; b++) {
    t[b] = b;
    for (int i = 0; i < 8; i++) t[b] = t[b] & 1 ? t[b] >> 1 ^ 0xEDB88320u : t[b] >> 1;
  }
  return t;
}
inline constexpr auto kTable = make_table();

// c: the CRC's register (the CRC's complement). A byte at a time: only the PC's tools and tests come here, and a phone
// whose CPU has no instruction for it.
inline uint32_t by_table(uint32_t c, const uint8_t *p, size_t n) {
  for (; n; p++, n--) c = c >> 8 ^ kTable[(c ^ *p) & 255];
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
