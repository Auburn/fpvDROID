// fpvDROID radio: the radio's IQ recordings (recording.h) as wifi-sdr's pk48 (pk48.h), lossless, for the Signal tab's
// IQ capture: the app puts the .pk48 in one .zip with the .json, the .seq and the log (DevTools.kt). Packed while the
// recording is made, a bank at a time, on the recording's own thread (recording.h).
//
// The .pk48 is wifi-sdr's (src/pk48.h, its README's "Recording format"; its tools/pk48.py and wsdr_probe unpack read
// it): the file header (layout 0, the 8812BU's words; the banks' length), then the LA words the two antennas' samples
// came as, per instant path A's I and Q and path B's in bits [11:0], [23:12], [35:24] and [47:36] (the 12-bit values
// a .cs16 has << 4), packed a bank at a time, each bank a u32 header and its payload. The banks are the radio's (the
// .json's bank_samples too), so the last one is filled out with zeros and the .json's samples says where the
// recording ends. tools/iq_file.h reads it back for kp_replay, hdz_replay and kp_sim.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>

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

// The capture's words: the 8812BU's (not an 8812CU's).
constexpr uint16_t kCaptureLayout = 0;

// The .pk48's file header, its banks `bank` words long (a multiple of 32), into out (wsdr::pk48::kFileHeader bytes).
inline void capture_header(uint8_t *out, size_t bank) {
  wsdr::pk48::file_header(out, static_cast<uint32_t>(bank), kCaptureLayout);
}

// One bank of a capture: n of the stream's words (n <= bank, a bank's worth of them in `words`), filled out to
// `bank` with zeros and their bits above the four samples' cleared (as the radio reads them: none of the samples'),
// then packed into out (wsdr::pk48::max_bytes(bank)). Returns the bytes packed. `words` is changed.
inline size_t pack_bank(uint64_t *words, size_t n, size_t bank, uint8_t *out) {
  constexpr uint64_t kSamples = (uint64_t(1) << 48) - 1;
  for (size_t i = 0; i < n; i++) words[i] &= kSamples;
  std::fill(words + n, words + bank, uint64_t(0));
  return wsdr::pk48::encode(reinterpret_cast<const uint8_t *>(words), bank, out, kCaptureLayout);
}

}  // namespace kp
