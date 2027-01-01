// SPDX-License-Identifier: GPL-2.0-or-later
//
// What the air unit says of the link, and what follows for our replies. It says it in the control message of its MCS 0
// bursts: whether it has a link, whether it is in pairing mode, which receivers it serves, and that it has taken one.
// The layout is the access point's "full" control message of the AR8030 radio (as Open8030 and
// bkleiner/tinkerglass-mod-fpvos describe it). Pure logic: no radio, no clock, no lock.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace fpvos {

using Id = std::array<uint8_t, 4>;

struct AirSays {
  Id air{};               // its own address
  bool pairing = false;   // in pairing mode
  bool free = false;      // it has no link
  bool serves_us = false; // (free) our address is among those it serves
  bool took_us = false;   // it has given us its link
};

// The message's CRC-8 (byte 2, which holds it, counts as zero).
inline uint8_t control_crc(const uint8_t *m, size_t n) {
  static constexpr uint8_t kBasis[8] = {0x04, 0x08, 0x10, 0x20, 0x23, 0x25, 0x29, 0x31};
  uint8_t acc = 0;
  for (size_t i = 0; i < n; i++) {
    const uint8_t in = uint8_t(acc ^ (i == 2 ? 0 : m[i]));
    acc = 0;
    for (int b = 0; b < 8; b++)
      if (in >> b & 1) acc ^= kBasis[b];
  }
  return acc;
}

// false: not such a message (short, damaged or of another kind).
inline bool read_control(const uint8_t *m, size_t size, const Id &us, AirSays &says) {
  if (!m || size < 32 || m[0] < 32 || m[0] > size || control_crc(m, m[0]) != m[2]) return false;
  const size_t length = m[0];
  const uint32_t ext = uint32_t(m[28]) | uint32_t(m[29]) << 8 | uint32_t(m[30]) << 16 | uint32_t(m[31]) << 24;
  if (ext & ~0x3fu) return false;
  const unsigned slot = m[12] & 7u;  // (the first slot's record)
  says = {};
  std::memcpy(says.air.data(), m + 8, 4);
  says.pairing = (m[12] & 8u) != 0;
  says.free = slot == 1;
  says.took_us = slot == 5 && (ext & 1) && length >= 43 && (m[32] & 1) && !std::memcmp(m + 35, us.data(), 4);
  if (!says.free) return true;
  // the lists behind the bitmap, in the bitmap's order: two of bytes, then the receivers it serves
  size_t p = 32;
  for (int list = 0; list < 3; list++) {
    if (!(ext >> list & 1)) continue;
    if (p >= length) return true;
    const size_t count = m[p++], bytes = list == 2 ? count * 4 : count;
    if (p + bytes > length) return true;
    if (list == 2)
      for (size_t k = 0; k < count; k++) says.serves_us = says.serves_us || !std::memcmp(m + p + 4 * k, us.data(), 4);
    p += bytes;
  }
  return true;
}

// The link as the air unit has it.
struct AirState {
  enum class Event { None, Login, Taken };
  Id us{};
  Id air{};
  bool have_air = false;
  bool binding = false;  // pair with any air unit that is in pairing mode
  bool login = false;    // it has no link: the replies report state 1
  bool taken = false;    // it has given us its link since it last had none
  bool foreign = false;  // it serves another receiver, not us

  Event heard(const AirSays &s) {
    const bool ours = have_air && s.air == air;
    if (s.pairing != binding) {
      // a paired air unit that is pairing is not for us; and while binding, one that is not pairing only if it is the
      // one we were pairing with, now done with it, and with us
      if (s.pairing || !ours || !(s.took_us || (s.free && s.serves_us))) return Event::None;
      binding = false;
    }
    if (s.took_us && ours) {
      taken = true, foreign = false;
      if (!login) return Event::None;
      login = false;
      return Event::Taken;
    }
    if (!s.free) {
      if (!s.pairing && !s.took_us) foreign = true, taken = false;
      return Event::None;
    }
    if (!s.pairing) {
      foreign = !s.serves_us;
      if (foreign) {
        taken = false;
        return Event::None;
      }
    }
    air = s.air, have_air = true;
    taken = false;
    if (login) return Event::None;
    login = true;
    return Event::Login;
  }
};

}  // namespace fpvos
