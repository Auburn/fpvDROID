// SPDX-License-Identifier: GPL-2.0-or-later
#include "decode.h"

#include <cstdio>
#include <cstring>

namespace ar8030 {
namespace {

inline int bit_of(const Bits &b, int i) { return b[i >> 3] >> (7 - (i & 7)) & 1; }

}  // namespace

bool Layout::load(const std::string &path) {
  FILE *f = std::fopen(path.c_str(), "rb");
  if (!f) return false;
  bool ok = true;
  const auto get = [&](void *to, size_t n) { ok = ok && std::fread(to, 1, n, f) == n; };
  const auto get16 = [&] {
    uint16_t v = 0;
    get(&v, 2);
    return v;
  };
  const auto get_check = [&](Check &c) {
    c.at.resize(get16() % (kBlockBits + 1));
    get(c.at.data(), 2 * c.at.size());
    get(c.parity, 2);
    for (uint16_t at : c.at) ok = ok && at < kBlockBits;
  };
  char magic[8];
  get(magic, 8);
  ok = ok && !std::memcmp(magic, "AR8030L1", 8);
  get(reference.data(), sizeof reference);
  get(pattern.data(), sizeof pattern);
  get(tones.data(), sizeof tones);
  get(_at.data(), sizeof _at);
  get(_inv[0].data(), _inv[0].size());
  get(_inv[1].data(), _inv[1].size());
  _unsent.resize(get16() % (kPayload * 8 + 1));
  for (Unsent &u : _unsent) {
    u.bit = get16();
    uint8_t n = 0;
    get(&n, 1);
    u.checks.resize(n);
    for (Check &c : u.checks) get_check(c);
    ok = ok && u.bit < kPayload * 8;
  }
  _video.resize(get16() % 1000);
  for (Check &c : _video) get_check(c);
  std::fclose(f);
  for (uint16_t t : tones) ok = ok && t < kTones;
  for (uint16_t at : _at) ok = ok && at < kBlockBits;
  return ok;
}

size_t Layout::apply(int block, const Bits &bits, Payload &payload) const {
  const auto parity = [&](const Check &c) {
    int p = 0;
    for (uint16_t at : c.at) p ^= bit_of(bits, at);
    return p ^ c.parity[block];
  };
  // A packet of video holds 260 bytes of the stream, or fewer with zeros behind them (the end of a picture, say). The
  // first eight of the checks hold for the full ones only; the others for both. A block that fails one of those is
  // not video.
  int failed[8] = {}, shorter = 0;
  for (size_t i = 0; i < _video.size(); i++) {
    const int f = parity(_video[i]);
    if (i < 8) failed[i] = f, shorter |= f;
    else if (f) return 0;
  }
  payload.fill(0);
  const auto put = [&](int i, int v) {
    const uint8_t mask = uint8_t(0x80 >> (i & 7));
    if (v) payload[i >> 3] |= mask;
    else payload[i >> 3] &= uint8_t(~mask);
  };
  for (int i = 0; i < kPayload * 8; i++) put(i, bit_of(bits, _at[i]) ^ _inv[block][i]);
  for (const Unsent &u : _unsent) {
    size_t ones = 0;
    for (const Check &c : u.checks) ones += parity(c);
    put(u.bit, ones * 2 > u.checks.size());
    if (!shorter) continue;
    // (in a short packet the checks do not all agree: for these bits, one that is right every time, from recordings
    // beside what the AR8030 delivered. Two more, in bytes 21 and 24, have none and stay with the vote.)
    if (u.bit == 63 * 8 + 7 && u.checks.size() > 3) put(u.bit, parity(u.checks[3]));
    if (u.bit == 82 * 8 + 7 && u.checks.size() > 1) put(u.bit, parity(u.checks[1]) ^ failed[2]);
    if (u.bit == 117 * 8 + 3 && !u.checks.empty()) put(u.bit, parity(u.checks[0]));
  }
  size_t len = kPayload;
  if (shorter) {
    for (const Unsent &u : _unsent) {  // (a lone unsent bit among the zeros behind the data is not data)
      const size_t byte = u.bit >> 3;
      const uint8_t mask = uint8_t(0x80 >> (u.bit & 7));
      if (byte >= 3 && payload[byte] == mask && !payload[byte - 1] && !payload[byte - 2] && !payload[byte - 3])
        payload[byte] = 0;
    }
    while (len && !payload[len - 1]) len--;
  }
  if (payload == Payload{}) return 0;  // (filler: video never has so long a run of zeros)
  // (the flight controller's telemetry shares the link, in packets of its own that start FE A5)
  if (payload[0] == 0xfe && payload[1] == 0xa5) return 0;
  return len;
}

}  // namespace ar8030
