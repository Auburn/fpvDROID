// fpvDROID radio: one of the radio's IQ recordings (recording.h: PREFIX.cs16 and PREFIX_b.cs16) packed losslessly
// as wifi-sdr's pk48 (pk48.h), for the Signal tab's IQ capture: the app puts it in one .zip with the .json, the .seq
// and the log (DevTools.kt). Packed after the recording has ended, not while the DSP thread writes it.
//
// The .pk48 is wifi-sdr's (src/pk48.h, its README's "Recording format"; its tools/pk48.py and wsdr_probe unpack read
// it): the file header (layout 0, the 8812BU's words; the banks' length), then the LA words the two antennas' samples
// came as, per instant path A's I and Q and path B's in bits [11:0], [23:12], [35:24] and [47:36] (each .cs16 int16
// >> 4, its 12-bit value), packed a bank at a time, each bank a u32 header and its payload. The banks are the
// radio's (the .json's bank_samples too), so the last one is filled out with zeros and the .json's samples says
// where the recording ends. tools/iq_file.h reads it back for kp_replay, hdz_replay and kp_sim.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "pk48.h"

namespace kp {

// One instant as an LA word: path A's I and Q, then path B's (a and b: I, Q as .cs16 has them, the 12-bit value
// << 4), in bits [11:0], [23:12], [35:24] and [47:36].
inline uint64_t la_word(const int16_t *a, const int16_t *b) {
  const auto f = [](int16_t v) { return static_cast<uint64_t>(static_cast<uint16_t>(v) >> 4); };
  return f(a[0]) | f(a[1]) << 12 | f(b[0]) << 24 | f(b[1]) << 36;
}

// Path `path`'s I and Q (0: A, 1: B) of an LA word into iq, as .cs16 has them (the 12-bit value << 4).
inline void la_iq(uint64_t word, int path, int16_t *iq) {
  const uint64_t w = word >> (24 * path);
  iq[0] = static_cast<int16_t>(static_cast<uint16_t>(w << 4));
  iq[1] = static_cast<int16_t>(static_cast<uint16_t>((w >> 12) << 4));
}

// Packs `samples` instants of PREFIX.cs16 (`a`) and PREFIX_b.cs16 (`b`; "" or a file that cannot be opened: path B's
// fields are 0, as they are past its end) in banks of `bank` words (a multiple of 32). `out` is given the packed
// bytes as they come, with the bytes of the two .cs16 files read so far; false from it stops the packing. Returns the
// bytes packed; -1: `a` cannot be read or is shorter than `samples`, `bank` is no multiple of 32, or `out` stopped.
inline int64_t pack_capture(const std::string &a, const std::string &b, uint64_t samples, size_t bank,
                            const std::function<bool(const uint8_t *, size_t, uint64_t)> &out) {
  if (bank == 0 || bank % wsdr::pk48::kBlock != 0) return -1;
  const auto close = [](FILE *f) { if (f) std::fclose(f); };
  std::unique_ptr<FILE, decltype(close)> fa(std::fopen(a.c_str(), "rb"), close);
  std::unique_ptr<FILE, decltype(close)> fb(b.empty() ? nullptr : std::fopen(b.c_str(), "rb"), close);
  if (!fa) return -1;
  constexpr size_t kBanksAChunk = 32;  // given to `out` together: ~1 MiB of each .cs16 at 8192 a bank
  std::vector<int16_t> ia(2 * bank), ib(2 * bank);
  std::vector<uint64_t> words(bank);
  const uint16_t layout = wsdr::pk48::layout_for(false);  // the 8812BU's words (not an 8812CU's)
  std::vector<uint8_t> packed(wsdr::pk48::kFileHeader + kBanksAChunk * wsdr::pk48::max_bytes(bank));
  wsdr::pk48::file_header(packed.data(), static_cast<uint32_t>(bank), layout);
  uint64_t done = 0, read = 0;
  int64_t total = 0;
  size_t have = wsdr::pk48::kFileHeader, banks = 0;  // bytes in `packed` (the file header first), banks in it
  while (done < samples) {
    const size_t n = static_cast<size_t>(std::min<uint64_t>(bank, samples - done));
    if (std::fread(ia.data(), 4, n, fa.get()) != n) return -1;
    size_t nb = fb ? std::fread(ib.data(), 4, n, fb.get()) : 0;
    read += 4 * (n + nb);
    std::fill(ib.begin() + 2 * nb, ib.end(), int16_t(0));
    std::fill(ia.begin() + 2 * n, ia.end(), int16_t(0));
    for (size_t i = 0; i < bank; i++) words[i] = la_word(&ia[2 * i], &ib[2 * i]);
    have += wsdr::pk48::encode(reinterpret_cast<const uint8_t *>(words.data()), bank, packed.data() + have, layout);
    done += n;
    if (++banks == kBanksAChunk || done == samples) {
      if (!out(packed.data(), have, read)) return -1;
      total += static_cast<int64_t>(have);
      have = banks = 0;
    }
  }
  return total;
}

}  // namespace kp
