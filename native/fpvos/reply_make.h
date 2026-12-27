// A command reply the app makes itself, from the command alone: no recording of that command.
//
// Four steps, each checked against the Python tools that found them (native/tests/reply_msg.py, reply_say.py,
// native/tools/ar_txtest_frame.py), whose answers are saved by native/tests/reply_export.py:
//   1. the 800 message bits: air_message(sequence, command, payload), then zeros (what the goggles send);
//   2. the 3024 bits of the reply: a base reply with its message changed, and the checksum-type bits that follow the
//      message (a linear code over GF(2), learned: tables from the export);
//   3. the radio signal: a recorded carrier burst of the goggles' reply with the tones of the changed bits turned over;
//   4. the 802.11n frame body whose air signal imitates that burst (least squares for the tones, then a Viterbi pass).
// Portable C++ (no x86-only code). Slow steps (3, 4) take seconds: call from a thread of their own.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <future>
#include <mutex>
#include <map>
#include <string>
#include <vector>

#include "../ar8030/ldpc.h"
#include "header.h"
#include "packet.h"

namespace kp::reply {

using cd = std::complex<double>;
constexpr double kPi = 3.14159265358979323846;

// ---------------------------------------------------------------- the message ----
inline std::vector<uint8_t> crc32c(const std::vector<uint8_t> &f) {
  uint32_t c = 0;
  for (uint8_t b : f) {
    c ^= b;
    for (int i = 0; i < 8; i++) c = (c & 1) ? (c >> 1) ^ 0x82F63B78u : c >> 1;
  }
  return {uint8_t(c), uint8_t(c >> 8), uint8_t(c >> 16), uint8_t(c >> 24)};
}

// FE A5, check, sequence, length, command, payload, 0, CRC-32C (as native/ar8030/link.cpp's).
inline std::vector<uint8_t> air_message(int seq, int command, const std::vector<uint8_t> &payload) {
  const unsigned n = unsigned(payload.size() + 1) << 4;
  std::vector<uint8_t> f = {0xFE, 0xA5, uint8_t((seq + (n & 0xFF) + (n >> 8)) & 0xFF), uint8_t(seq), uint8_t(n & 0xFF),
                            uint8_t(n >> 8), uint8_t(command)};
  f.insert(f.end(), payload.begin(), payload.end());
  f.push_back(0);
  const std::vector<uint8_t> c = crc32c(f);
  f.insert(f.end(), c.begin(), c.end());
  return f;
}

// The 800 message bits of a reply: the message bytes, then zeros to 100 bytes, most significant bit first.
inline std::vector<uint8_t> message_bits(const std::vector<uint8_t> &message) {
  std::vector<uint8_t> bits(800, 0);
  for (size_t i = 0; i < message.size() && i < 100; i++)
    for (int k = 0; k < 8; k++) bits[i * 8 + k] = (message[i] >> (7 - k)) & 1;
  return bits;
}

// ---------------------------------------------------------------- the tables ----
constexpr int kCarrierSequence = 208;  // the sequence number of the reply the carrier burst was (see block_of_packet)
struct Tables {
  std::vector<int16_t> col, free_cols, names, have, seqc, tones;
  std::vector<uint8_t> inv, G, SOL, carrier_bits;  // G: names x free (0/1), SOL: 14 x 808
  std::vector<uint8_t> W;  // wl.u8: what each data bit (144) and each data length (9..18) does to the 3024 reply bits
  std::vector<int16_t> par;  // par.i16: where in the reply each parity bit of the code is (-1: not known); may be empty
  std::vector<int16_t> pair;  // pair.i16: the data position of each bit of a pairing reply's code word; may be empty
  std::vector<int16_t> full;    // full.i16: where in the reply each of the 2304 code bits is; may be empty
  std::vector<int32_t> length;  // length.i32: the header check's constant for each message length (-1: not known)
  // reply16.u8, reply18.u8: recorded command replies (3024 bits) of 16 and 18 bytes of message; may be empty
  std::vector<uint8_t> said16, said18;
  int ask_mcs = -1;             // a rate above 6 to ask the air unit for (join_control), or -1
  packet::Identity recorded{};  // recorded.id: the ground the carrier burst was recorded from
  std::vector<uint8_t> header_seq;  // the sequence numbers the link's replies go under (join.ctr, or 0..81)
  std::vector<uint8_t> record;  // record.u8: bytes 14..32 of a command reply (3 unexplained, then the 16-byte record)
  std::vector<std::complex<float>> carrier, symbols;  // the carrier burst at 20 MS/s; its 14 data symbols x 216 tones
  std::map<std::string, double> meta;
  std::string error;

  static std::vector<uint8_t> read_file(const std::string &path) {
    std::vector<uint8_t> v;
    if (FILE *f = std::fopen(path.c_str(), "rb")) {
      std::fseek(f, 0, SEEK_END);
      v.resize(size_t(std::ftell(f)));
      std::fseek(f, 0, SEEK_SET);
      v.resize(std::fread(v.data(), 1, v.size(), f));
      std::fclose(f);
    }
    return v;
  }
  template <class T>
  bool load_vec(const std::string &dir, const char *name, std::vector<T> &out) {
    const std::vector<uint8_t> b = read_file(dir + name);
    if (b.empty()) return error = std::string(name) + " is missing", false;
    out.resize(b.size() / sizeof(T));
    std::memcpy(out.data(), b.data(), out.size() * sizeof(T));
    return true;
  }
  static constexpr size_t kData = 144, kMin = 9, kMax = 18, kRows = kData + kMax - kMin + 1;
  bool load(const std::string &dir) {  // dir ends with a separator
    if (!(load_vec(dir, "col.i16", col) && load_vec(dir, "inv.u8", inv) && load_vec(dir, "free.i16", free_cols) &&
          load_vec(dir, "names.i16", names) && load_vec(dir, "G.u8", G) && load_vec(dir, "have.i16", have) &&
          load_vec(dir, "SOL.u8", SOL) && load_vec(dir, "seqc.i16", seqc) && load_vec(dir, "tones.i16", tones) &&
          load_vec(dir, "carrier_bits.u8", carrier_bits) && load_vec(dir, "carrier.cf32", carrier) &&
          load_vec(dir, "symbols.cf32", symbols)))
      return false;
    if (!load_vec(dir, "par.i16", par) || par.size() != 1152) par.clear(), error.clear();
    if (!load_vec(dir, "pair.i16", pair) || pair.size() != 1152) pair.clear(), error.clear();
    if (!load_vec(dir, "full.i16", full) || full.size() != 2304 ||
        !load_vec(dir, "length.i32", length) || length.size() != 256)
      full.clear(), length.clear(), error.clear();
    said16 = read_file(dir + "reply16.u8"), said18 = read_file(dir + "reply18.u8");
    record = read_file(dir + "record.u8");
    if (record.size() != 19) record.clear();
    if (const std::vector<uint8_t> id = read_file(dir + "recorded.id"); id.size() >= 4) std::copy_n(id.begin(), 4, recorded.begin());
    header_seq.clear();
    for (uint8_t c : read_file(dir + "join.ctr"))
      if (const uint8_t q = uint8_t(c ^ kCarrierSequence); std::find(header_seq.begin(), header_seq.end(), q) == header_seq.end()) header_seq.push_back(q);
    if (header_seq.empty())
      for (int q = 0; q < 82; q++) header_seq.push_back(uint8_t(q));
    W = read_file(dir + "wl.u8");
    if (W.size() != kRows * 3024) W.clear();
    const std::vector<uint8_t> m = read_file(dir + "meta.txt");
    std::string text(m.begin(), m.end()), key;
    size_t at = 0;
    while (at < text.size()) {
      size_t e = text.find('\n', at);
      if (e == std::string::npos) e = text.size();
      const std::string line = text.substr(at, e - at);
      const size_t sp = line.find(' ');
      if (sp != std::string::npos) meta[line.substr(0, sp)] = std::atof(line.c_str() + sp + 1);
      at = e + 1;
    }
    return meta.count("start") && meta.count("lo") ? true : (error = "meta.txt is wrong", false);
  }
};

// ---------------------------------------------------------------- 2: the reply's bits ----
inline int seq_of(const Tables &T, const std::vector<uint8_t> &r) {
  int s = 0;
  for (int i = 0; i < 8; i++) s |= int(r[size_t(T.seqc[size_t(i)])]) << i;
  return s;
}

// `base`: the 3024 bits of a command reply (its sequence number stays). `message`: the 800 new message bits.
inline std::vector<uint8_t> change(const Tables &T, const std::vector<uint8_t> &base, const std::vector<uint8_t> &message) {
  const size_t F = T.free_cols.size(), N = T.names.size();
  std::vector<int> index(3024, -1);
  for (size_t k = 0; k < F; k++) index[size_t(T.free_cols[k])] = int(k);
  std::vector<uint8_t> dm(808, 0), df(F, 0);
  for (size_t j = 0; j < 800; j++) dm[j] = (base[size_t(T.col[j])] ^ T.inv[j]) ^ message[j];  // (the 8 sequence bits: 0)
  std::vector<uint8_t> dbody(14, 0);
  for (size_t r = 0; r < 14; r++) {
    int s = 0;
    for (size_t j = 0; j < 808; j++) s ^= T.SOL[r * 808 + j] & dm[j];
    dbody[r] = uint8_t(s & 1);
  }
  for (size_t j = 0; j < 800; j++)
    if (dm[j]) df[size_t(index[size_t(T.col[j])])] ^= 1;
  for (size_t k = 0; k < T.have.size(); k++)
    if (dbody[k]) df[size_t(index[size_t(T.have[k])])] ^= 1;
  std::vector<uint8_t> out = base;
  for (size_t k = 0; k < F; k++) out[size_t(T.free_cols[k])] ^= df[k];
  for (size_t n = 0; n < N; n++) {
    int s = 0;
    const uint8_t *g = &T.G[n * F];
    for (size_t k = 0; k < F; k++) s ^= g[k] & df[k];
    out[size_t(T.names[n])] ^= uint8_t(s & 1);
  }
  return out;
}

// `base` (a real reply of 9 to 18 data bytes) made to carry `message`, no longer than the base's own data. The reply
// keeps its length: its header stays, and the air unit takes as many bytes as the base carried (a shorter message is
// followed by zeros; a longer one would arrive cut). W has what each data bit does to the reply, fitted to 8,500 replies
// of the goggles (held out: no bit wrong). Empty if it cannot be done.
inline std::vector<uint8_t> change_to(const Tables &T, const std::vector<uint8_t> &base, const std::vector<uint8_t> &message) {
  if (T.W.empty() || message.size() > Tables::kData / 8) return {};
  const std::vector<uint8_t> now = message_bits(message);
  std::vector<uint8_t> d(3024, 0);
  for (size_t i = 0; i < Tables::kData; i++)
    if ((base[size_t(T.col[i])] ^ T.inv[i]) != now[i])
      for (size_t b = 0; b < 3024; b++) d[b] ^= T.W[i * 3024 + b];
  // (tones 189..194 of each symbol are blanked by the adapter, so nothing was learned there: the old rule, near enough)
  std::vector<uint8_t> out = change(T, base, now);
  for (size_t b = 432; b < 3024; b++)
    if (b % 216 < 189 || b % 216 > 194) out[b] = base[b] ^ d[b];
  for (size_t j = 0; j < 800; j++) out[size_t(T.col[j])] = now[j] ^ T.inv[j];
  return out;
}

inline uint16_t crc16(const uint8_t *p, size_t n) {  // CCITT, from 0
  uint16_t c = 0;
  for (size_t i = 0; i < n; i++) {
    c ^= uint16_t(p[i] << 8);
    for (int k = 0; k < 8; k++) c = uint16_t((c & 0x8000) ? (c << 1) ^ 0x1021 : c << 1);
  }
  return c;
}

// The parity of `info` (kRows x z bits) in the downlink's code cut to blocks of z (96: full-rate replies, 48: pairing).
inline std::vector<uint8_t> parity_of(const uint8_t *info, int z) {
  constexpr int Z = ar8030::Code::kZ, R = ar8030::Code::kRows;
  const ar8030::Code::Rows rows = ar8030::Code::base(false);
  std::vector<uint8_t> s(size_t(R * z), 0), p(size_t(R * z), 0);
  for (int r = 0; r < R; r++)
    for (const auto &e : rows[size_t(r)]) {
      const int column = e.col / Z, shift = e.shift * z / Z;
      if (column >= R) continue;  // (a parity column)
      for (int i = 0; i < z; i++) {
        const int q = column * z + (i + shift) % z;
        s[size_t(r * z + i)] ^= (info[q / 8] >> (7 - q % 8)) & 1;
      }
    }
  for (int i = 0; i < z; i++)
    for (int r = 0; r < R; r++) p[size_t(i)] ^= s[size_t(r * z + i)];
  for (int i = 0; i < z; i++) p[size_t(z + i)] = s[size_t(i)] ^ p[size_t((i + 7 * z / Z) % z)];
  for (int r = 1; r < R - 1; r++)
    for (int i = 0; i < z; i++)
      p[size_t((r + 1) * z + i)] = s[size_t(r * z + i)] ^ p[size_t(r * z + i)] ^ (r == 5 ? p[size_t(i)] : 0);
  return p;
}

// ---------------------------------------------------------------- a reply from nothing recorded ----
// A full-rate reply is 144 bytes, coded (802.16e rate 1/2, z = 96, no scrambler) into 2304 bits with fixed places.
// Byte 1: 0, or the message's length + 4. Byte 4: the counter's low 4 bits in the high nibble. 7..8: a check of the
// header (bytes 9..12, or 9..13 and a constant that goes with the length). 9: the counter. Without a message the
// report is bytes 13..28. With one: 12 = 1, 13 = flags, 14..16 (unexplained, no meaning seen), report 17..32, message
// from 33. 142..143: CRC-16 of all before them. Rebuilds all 130,663 replies recorded from the goggles.

// Empty if a message of that length cannot be said; a message of a length never seen is padded with zeros to the next.
inline std::vector<uint8_t> block_of(const Tables &T, int counter, const uint8_t report[16], const std::vector<uint8_t> &message = {},
                                     const std::array<uint8_t, 3> &mid = {}, uint8_t flags = 0x13, int length = 0) {
  std::vector<uint8_t> b(144, 0);
  b[4] = uint8_t((counter & 15) << 4), b[9] = uint8_t(counter);
  uint16_t check;
  if (message.empty() && !length) {
    std::memcpy(&b[13], report, 16);
    const uint8_t head[4] = {b[9], 0, 0, 0};
    check = crc16(head, 4);
  } else {
    if (T.length.size() != 256) return {};
    int n = length ? length : int(message.size()) + 4;
    while (n < 256 && T.length[size_t(n)] < 0) n++;
    if (n >= 256 || message.size() > 100) return {};
    b[1] = uint8_t(n), b[12] = 1, b[13] = flags;
    std::copy(mid.begin(), mid.end(), b.begin() + 14);
    std::memcpy(&b[17], report, 16);
    std::copy(message.begin(), message.end(), b.begin() + 33);
    const uint8_t head[8] = {b[9], 0, 0, 1, flags, 0, 0, 0};
    check = uint16_t(crc16(head, 8) ^ T.length[size_t(n)]);
  }
  b[7] = uint8_t(check), b[8] = uint8_t(check >> 8);
  const uint16_t all = crc16(b.data(), 142);
  b[142] = uint8_t(all >> 8), b[143] = uint8_t(all);
  return b;
}

// The 3024 reply bits of a block: the carrier's pilots, the header area for its sequence number and the code word.
inline std::vector<uint8_t> bits_of(const Tables &T, const std::vector<uint8_t> &block) {
  if (block.size() != 144 || T.full.size() != 2304 || T.carrier_bits.size() != 3024) return {};
  std::vector<uint8_t> out = T.carrier_bits;
  const std::vector<uint8_t> h = header::bits(block[4] >> 4, header::none());
  std::copy(h.begin(), h.end(), out.begin());
  const std::vector<uint8_t> p = parity_of(block.data(), ar8030::Code::kZ);
  for (size_t i = 0; i < 2304; i++)
    out[size_t(T.full[i])] = i < 1152 ? uint8_t((block[i / 8] >> (7 - i % 8)) & 1) : p[i - 1152];
  return out;
}

// ---------------------------------------------------------------- a reply from its packet (packet.h) ----
// Reply bits are read against the recorded carrier burst, itself a reply: a report alone, linked, on 5839 MHz, number
// 208, from the recorded ground. So a block is the packet XOR that one, and all its checks, being linear, follow.
// (Every reply recorded from the goggles, 130,663, is one of these packets.)
inline std::vector<uint8_t> carrier_packet(const Tables &T) {
  packet::Report r;
  r.ground = T.recorded;
  return packet::packet_of(kCarrierSequence, r);
}
inline std::vector<uint8_t> block_of_packet(const Tables &T, const std::vector<uint8_t> &p) {
  std::vector<uint8_t> b(144, 0);
  const std::vector<uint8_t> c = carrier_packet(T);
  if (p.size() > 142) return {};
  std::copy(p.begin(), p.end(), b.begin());
  for (size_t i = 0; i < c.size(); i++) b[i] ^= c[i];
  uint16_t all = 0;
  for (int i = 0; i < 142; i++) {
    all ^= uint16_t(b[size_t(i)] << 8);
    for (int k = 0; k < 8; k++) all = uint16_t((all & 0x8000) ? (all << 1) ^ 0x1021 : all << 1);
  }
  b[142] = uint8_t(all >> 8), b[143] = uint8_t(all);
  return b;
}
// What the frame headers of a link's replies say, by their place in the run of them: nothing at first, then MCS 3, 5 and
// 6 asked for in turn, each three times and then confirmed. (The schedule of the goggles' own join, as recorded. Where the
// goggles sent their ranging numbers instead, between the first messages, nothing is said here.)
// `top` (or -1): a faster rate still, asked for once 6 has been, by the last ten, which come round again and again.
inline constexpr size_t kLastPlace = 81;
inline header::Control join_control(size_t place, int top = -1) {
  if (top > 6 && place >= 72) return header::rate(top, place < 76);
  if (place == 0 || place == 2 || place == 10 || place == 16 || place == 20) return header::rate(-1, false);
  if (place < 29) return header::none();
  if (place < 50) return header::rate(3, place < 32);
  if (place < 68) return header::rate(5, place < 53);
  return header::rate(6, place < 71);
}

// The packet as it is sent; `turned` (3024 bits) as the frame maker takes them. A packet the air unit would throw away
// is not made. `place`: in the run of replies (join_control).
inline std::vector<uint8_t> bits_of_packet(const Tables &T, const std::vector<uint8_t> &p, size_t place,
                                           const header::Control *control = nullptr) {
  packet::Read check;
  if (T.full.size() != 2304 || T.carrier_bits.size() != 3024 || !packet::read(p.data(), p.size(), check)) return {};
  const std::vector<uint8_t> block = block_of_packet(T, p);
  if (block.empty()) return {};
  std::vector<uint8_t> out = T.carrier_bits;
  const std::vector<uint8_t> h = header::bits(block[4] >> 4, control ? *control : join_control(place, T.ask_mcs));
  std::copy(h.begin(), h.end(), out.begin());
  const std::vector<uint8_t> parity = parity_of(block.data(), ar8030::Code::kZ);
  for (size_t i = 0; i < 2304; i++)
    out[size_t(T.full[i])] = i < 1152 ? uint8_t((block[i / 8] >> (7 - i % 8)) & 1) : parity[i - 1152];
  return out;
}

// ---------------------------------------------------------------- a command ----
// The record of a command reply: a type byte, the channel the ground takes itself to be on, a CRC-16 (low byte first,
// with a fixed offset: kept as the recorded one has it), an 8-byte pair of identities (air unit, then ground) and zeros.
inline bool command_ready(const Tables &T) { return T.full.size() == 2304 && T.record.size() == 19; }

// The 3024 bits of a reply saying `message` with the slot counter `counter`, on the channel of index `channel`, as the
// ground `id` (null: the recorded one). Empty if it cannot be built. `length`: byte 1, at least what the message needs
// (the goggles' own command replies say about 50).
inline std::vector<uint8_t> command_bits(const Tables &T, int counter, const std::vector<uint8_t> &message, int channel,
                                         const uint8_t *id = nullptr, int length = 50) {
  if (!command_ready(T) || channel < 0 || message.empty()) return {};
  std::array<uint8_t, 3> mid;
  std::copy_n(T.record.begin(), 3, mid.begin());
  uint8_t r[16];
  std::memcpy(r, T.record.data() + 3, 16);
  const auto plain_crc = [&r] {
    uint8_t c[16];
    std::memcpy(c, r, 16);
    c[2] = c[3] = 0;
    return crc16(c, 16);
  };
  const uint16_t offset = uint16_t(plain_crc() ^ (r[2] | r[3] << 8));
  r[1] = uint8_t(channel);
  if (id) std::memcpy(r + 8, id, 4);
  const uint16_t c = uint16_t(plain_crc() ^ offset);
  r[2] = uint8_t(c), r[3] = uint8_t(c >> 8);
  // Under the recorded ID: a recorded command reply that is long enough, with the message changed (change_to). This is
  // what the air unit takes. A block built whole, its codeword and checksum right, it does not take, with any header
  // tried; not known why (on the P1, 2026-12-24). The base's report and slot counter stay.
  const std::vector<uint8_t> &like = message.size() <= 16 ? T.said16 : T.said18;
  if (!id && like.size() == 3024 && message.size() <= 18)
    if (std::vector<uint8_t> bits = change_to(T, like, message); !bits.empty()) return bits;
  return bits_of(T, block_of(T, counter, r, message, mid, 0x13, std::max(length, int(message.size()) + 4)));
}

// ---------------------------------------------------------------- the channel ----
// The 3024 reply bits are one codeword of the downlink's own code (802.16e LDPC, n = 2304, rate 1/2) and a small header
// code in the first two symbols. The codeword's data: 33 bytes before the message, the message, 11 bytes after it. In it
// (bytes 13..28) is the ground's 16-byte report: its CRC-16 (bytes 2..3, low byte first) and at byte 5 the channel it
// takes itself to be on; the air unit leaves a reply naming another channel. The codeword's last two bytes are a CRC-16
// of all before them. All three are linear, so a reply is moved to another channel by the changes alone.

// The radio's own number of a channel (from the air unit's log); -1: not one.
inline int channel_index(int mhz) {
  static constexpr int kMhz[] = {5475, 5510, 5545, 5580, 5620, 5660, 5695, 5740, 5770, 5805, 5878};
  if (mhz == 5839) return 15;
  for (int i = 0; i < 11; i++)
    if (mhz == kMhz[i]) return 16 + i;
  return -1;
}

// The reply `bits` with the 16 bytes at the report's place changed: `change` is what differs (old XOR new, the two CRC
// bytes left 0). A reply that also carries a message (`with_message`) has 4 bytes ahead of its report, so the report
// is 4 bytes further on. The parity bits are turned; the changed data bits, whose places are not known, stay as they
// were, which the code puts right. False: it cannot be done.
inline bool change_report(const Tables &T, std::vector<uint8_t> &bits, const uint8_t change[16], bool with_message) {
  if (bits.size() != 3024 || T.par.size() != 1152) return false;
  uint8_t report[16], block[144] = {};
  std::memcpy(report, change, 16);
  const uint16_t own = crc16(report, 16);
  report[2] = uint8_t(own), report[3] = uint8_t(own >> 8);
  std::memcpy(block + (with_message ? 17 : 13), report, 16);
  const uint16_t all = crc16(block, 142);
  block[142] = uint8_t(all >> 8), block[143] = uint8_t(all);
  const std::vector<uint8_t> p = parity_of(block, ar8030::Code::kZ);
  for (size_t i = 0; i < p.size(); i++) {
    const int at = T.par[i];
    if (at >= 0 && at < 3024) bits[size_t(at)] ^= p[i];
  }
  return true;
}

// ---------------------------------------------------------------- pairing ----
// The reply an air unit takes while it has no link: 72 bytes of the same code with blocks of 48, each data position of
// symbols 2..13 sent on two tones. All 1,152 code bits have known places (pair.i16), so both data and parity are turned.
// Bytes 4 and 9 hold the slot counter, 7..8 a check that follows it alone, 70..71 a CRC-16 of all before them. In the
// report: the state (byte 4), channel (5), value (6) and the ground's identity (8..11), which the air unit logs.
inline void pairing_tones(int position, int &first, int &second) {
  constexpr int kPilot[3][2] = {{2, 1}, {8, 7}, {5, 4}};
  const int symbol = 2 + position / 96, n = position % 96;
  const auto tone = [&](int rank) {  // the rank-th tone of the symbol that is no pilot
    const int half = rank / 96, skip = kPilot[(symbol - 2) % 3][half];
    int left = rank % 96, t = 0;
    for (;; t++)
      if (t % 9 != skip && left-- == 0) break;
    return symbol * 216 + half * 108 + t;
  };
  first = tone(n), second = tone(n + 96);
}

// `change`: what differs in the report, as for change_report. `counter`: what differs in the slot counter (old XOR new;
// only its low 5 bits are known to the check).
inline bool change_pairing(const Tables &T, std::vector<uint8_t> &bits, const uint8_t change[16], bool with_message,
                           unsigned counter = 0) {
  if (bits.size() != 3024 || T.pair.size() != 1152 || counter > 31) return false;
  uint8_t report[16], block[72] = {};
  std::memcpy(report, change, 16);
  const uint16_t own = crc16(report, 16);
  report[2] = uint8_t(own), report[3] = uint8_t(own >> 8);
  std::memcpy(block + (with_message ? 17 : 13), report, 16);
  constexpr uint16_t kCheck[5] = {0xB476, 0x68ED, 0xF1CA, 0xC385, 0xA71B};
  uint16_t check = 0;
  for (int b = 0; b < 5; b++)
    if (counter >> b & 1) check ^= kCheck[b];
  block[4] = uint8_t(counter << 4), block[9] = uint8_t(counter);
  block[7] = uint8_t(check >> 8), block[8] = uint8_t(check);
  const uint16_t all = crc16(block, 70);
  block[70] = uint8_t(all >> 8), block[71] = uint8_t(all);
  const std::vector<uint8_t> p = parity_of(block, 48);
  for (int c = 0; c < 1152; c++) {
    const uint8_t turn = c < 576 ? (block[c / 8] >> (7 - c % 8)) & 1 : p[size_t(c - 576)];
    if (!turn) continue;
    int first, second;
    pairing_tones(T.pair[size_t(c)], first, second);
    bits[size_t(first)] ^= 1, bits[size_t(second)] ^= 1;
  }
  return true;
}

// The reply `bits`, made on the channel `from`, as sent on `to`. For replies without a report (all the app sends).
inline bool retarget(const Tables &T, std::vector<uint8_t> &bits, int from, int to) {
  const int a = channel_index(from), b = channel_index(to);
  if (bits.size() != 3024 || a < 0 || b < 0) return false;
  if (a == b) return true;
  uint8_t change[16] = {};
  change[5] = uint8_t(a ^ b);
  return change_report(T, bits, change, false);
}

// ---------------------------------------------------------------- FFT ----
class Fft {
 public:
  explicit Fft(size_t n) : _n(n) {
    if ((n & (n - 1)) == 0) {
      _pow2 = true;
    } else {
      _m = 1;
      while (_m < 2 * n - 1) _m <<= 1;
      _chirp.resize(n);
      for (size_t k = 0; k < n; k++) {
        const double a = kPi * double((k * k) % (2 * n)) / double(n);
        _chirp[k] = cd(std::cos(a), -std::sin(a));
      }
      std::vector<cd> b(_m, cd(0, 0));
      b[0] = std::conj(_chirp[0]);
      for (size_t k = 1; k < n; k++) b[k] = b[_m - k] = std::conj(_chirp[k]);
      _fb = b;
      radix2(_fb, false);
    }
  }
  size_t size() const { return _n; }
  void forward(std::vector<cd> &x) const { run(x, false); }
  void inverse(std::vector<cd> &x) const {
    run(x, true);
    const double s = 1.0 / double(_n);
    for (cd &v : x) v *= s;
  }

 private:
  static void radix2(std::vector<cd> &a, bool inv) {
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; i++) {
      size_t bit = n >> 1;
      for (; j & bit; bit >>= 1) j ^= bit;
      j ^= bit;
      if (i < j) std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
      const double ang = 2 * kPi / double(len) * (inv ? 1 : -1);
      const cd w(std::cos(ang), std::sin(ang));
      for (size_t i = 0; i < n; i += len) {
        cd wk(1, 0);
        for (size_t k = 0; k < len / 2; k++) {
          const cd u = a[i + k], v = a[i + k + len / 2] * wk;
          a[i + k] = u + v, a[i + k + len / 2] = u - v;
          wk *= w;
        }
      }
    }
  }
  void run(std::vector<cd> &x, bool inv) const {
    if (_pow2) return radix2(x, inv);
    if (inv)  // the inverse by conjugation
      for (cd &v : x) v = std::conj(v);
    std::vector<cd> a(_m, cd(0, 0));
    for (size_t k = 0; k < _n; k++) a[k] = x[k] * _chirp[k];
    radix2(a, false);
    for (size_t k = 0; k < _m; k++) a[k] *= _fb[k];
    radix2(a, true);
    const double s = 1.0 / double(_m);
    for (size_t k = 0; k < _n; k++) x[k] = a[k] * s * _chirp[k];
    if (inv)
      for (cd &v : x) v = std::conj(v);
  }
  size_t _n, _m = 0;
  bool _pow2 = false;
  std::vector<cd> _chirp, _fb;
};

// ---------------------------------------------------------------- 3: the burst ----
inline double bessel_i0(double x) {
  double sum = 1, term = 1;
  for (int k = 1; k < 60; k++) {
    term *= (x / (2 * k)) * (x / (2 * k));
    sum += term;
  }
  return sum;
}

// scipy.signal.resample_poly(x, up, down, window=("kaiser", 8.0)), the part the burst needs.
inline std::vector<cd> resample_poly(const std::vector<cd> &x, int up, int down) {
  const int mx = std::max(up, down), half = 10 * mx, taps = 2 * half + 1;
  const double fc = 1.0 / mx, beta = 8.0, i0b = bessel_i0(beta);
  std::vector<double> h(static_cast<size_t>(taps), 0.0);
  double sum = 0;
  for (int i = 0; i < taps; i++) {
    const double m = i - half, a = kPi * fc * m;
    const double sinc = m == 0 ? 1.0 : std::sin(a) / a;
    const double r = 2.0 * i / (taps - 1) - 1.0;
    const double win = bessel_i0(beta * std::sqrt(std::max(0.0, 1 - r * r))) / i0b;
    h[size_t(i)] = fc * sinc * win;
    sum += h[size_t(i)];
  }
  for (double &v : h) v = v / sum * up;
  const size_t outn = (x.size() * size_t(up) + size_t(down) - 1) / size_t(down);
  std::vector<cd> y(outn, cd(0, 0));
  for (size_t n = 0; n < outn; n++) {
    const long t = long(n) * down;  // in the upsampled grid; the filter is centred on `half`
    const long khi = (t + half) / up;
    long klo = t - half <= 0 ? 0 : (t - half + up - 1) / up;
    cd acc(0, 0);
    for (long k = klo; k <= khi && k < long(x.size()); k++) acc += x[size_t(k)] * h[size_t(t - k * up + half)];
    y[n] = acc;
  }
  return y;
}

// The carrier burst (size samples at 20 MS/s) with the tones of the bits that differ from the carrier's turned over.
inline std::vector<cd> burst_of(const Tables &T, const std::vector<uint8_t> &new_bits) {
  const int L = int(T.meta.at("L")), NFFT = int(T.meta.at("NFFT")), start = int(T.meta.at("start"));
  const size_t leny = size_t(T.meta.at("leny")), total = size_t(T.meta.at("nsamples"));
  const double cfo = T.meta.at("cfo"), FS = T.meta.at("FS"), fc = T.meta.at("fc");
  const long p = long(T.meta.at("p")), onset = long(T.meta.at("onset"));
  const int lead = int(T.meta.at("lead")), size = int(T.meta.at("size"));
  std::vector<cd> delta(leny, cd(0, 0)), circle(static_cast<size_t>(NFFT));
  for (int i = 0; i < NFFT; i++) circle[size_t(i)] = cd(std::cos(2 * kPi * i / NFFT), std::sin(2 * kPi * i / NFFT));
  for (int i = 0; i < 14; i++) {
    std::vector<int> k;
    for (int j = 0; j < 216; j++)
      if (T.carrier_bits[size_t(i * 216 + j)] != new_bits[size_t(i * 216 + j)]) k.push_back(j);
    if (k.empty()) continue;
    for (int n = 0; n < L; n++) {
      cd acc(0, 0);
      for (int j : k) {
        const long turn = (long(n - 26) * long(T.tones[size_t(j)])) % NFFT;
        const std::complex<float> sv = T.symbols[size_t(i * 216 + j)];
        acc += circle[size_t(turn < 0 ? turn + NFFT : turn)] * cd(sv.real(), sv.imag());
      }
      acc *= -2.0;
      const size_t at = size_t(start + (i + 2) * L) + size_t(n);
      if (at < leny) delta[at] += acc / double(NFFT);
    }
  }
  for (size_t n = 0; n < leny; n++) {
    const double a = 2 * kPi * cfo * double(n) / FS;
    delta[n] *= cd(std::cos(a), std::sin(a));
  }
  std::vector<cd> up = resample_poly(delta, 25, 7);
  up.resize(total, cd(0, 0));
  cd mean(0, 0);
  for (const auto &v : T.carrier) mean += cd(v.real(), v.imag());
  mean /= double(T.carrier.size());
  std::vector<cd> out(static_cast<size_t>(size), cd(0, 0));
  for (int n = 0; n < size; n++) {
    const size_t idx = size_t(onset - lead - p) + size_t(n);
    const double a = 2 * kPi * fc * double(p + long(idx)) / 20e6;
    const cd s(T.carrier[idx].real(), T.carrier[idx].imag());
    out[size_t(n)] = s + up[idx] * cd(std::cos(a), std::sin(a)) - mean;
  }
  return out;
}

// ---------------------------------------------------------------- 4: the frame body ----
class FrameMaker {
 public:
  FrameMaker(double lo, double hi, double off) : _lo(lo), _hi(hi), _off(off) {
    for (int i = 0, k = -28; k <= 28; k++)
      if (k) _used[i++] = k;
    for (int i = 0; i < 56; i++) {
      _bins[i] = (_used[i] + 64) % 64;
      _pilot[i] = _used[i] == -21 || _used[i] == -7 || _used[i] == 7 || _used[i] == 21;
    }
    for (int k = 0; k < kNcbps; k++) {
      const int i = 24 * (k % 13) + k / 13;
      _perm[k] = 3 * (i / 3) + (i + kNcbps - (13 * i) / kNcbps) % 3;
    }
    const int G[2] = {0133, 0171};
    for (int s = 0; s < 128; s++)
      for (int g = 0; g < 2; g++) _outbit[s][g] = __builtin_parity(unsigned(s & G[g]));
  }

  // The body (15374 bytes for a 34000-sample burst); `error_db`: how far the frame's air signal is from the burst.
  //
  // The tones wanted are the least squares answer: those whose signal, through the band, is nearest the burst. A symbol
  // later is the same sum 72 samples later, so with a transform over the symbols (kRound of them, as a circle) the sum
  // falls apart into kRound small ones, each of the 52 data tones against the few frequencies of the band that belong to
  // it. Their answers are matrices that are the same for every frame, worked out once (prepare).
  std::vector<uint8_t> make(const std::vector<cd> &burst, double *error_db = nullptr) const {
    const size_t wanted = burst.size() / kSym, ns = wanted + 2;
    if (!wanted || ns > kRound) return {};
    std::call_once(_once, [this] { prepare(); });
    // the pilots (802.11's polarity sequence)
    std::vector<cd> P(ns * 56, cd(0, 0));
    {
      std::vector<int> pol;
      int r[7] = {1, 1, 1, 1, 1, 1, 1};
      for (int i = 0; i < 127; i++) {
        const int b = r[6] ^ r[3];
        pol.push_back(1 - 2 * b);
        for (int k = 6; k > 0; k--) r[k] = r[k - 1];
        r[0] = b;
      }
      const int sg[4] = {1, 1, 1, -1};
      for (size_t s = 0; s < ns; s++)
        for (int i = 0, m = 0; i < 56; i++)
          if (_pilot[i]) P[s * 56 + size_t(i)] = double(sg[(m++ + int(s)) % 4] * pol[(s + 3) % 127]);
    }
    // the burst's spectrum in the band, at a mean power of 1
    std::vector<cd> t(kRound * kSym, cd(0, 0));
    for (size_t n = 0; n < wanted * kSym; n++) {
      const double a = -2 * kPi * _off * double(n) / kFs;
      t[n] = burst[n] * cd(std::cos(a), std::sin(a));
    }
    std::vector<cf> want = band_of(t);
    double power = 0;
    for (const cf &v : want) power += std::norm(v);
    power /= double(kRound * kSym) * double(wanted * kSym);
    if (!(power > 0)) return {};
    for (cf &v : want) v *= float(1 / std::sqrt(power));
    // The data tones: those for the burst, less those that undo the pilots, whose size is the frame's own.
    const std::vector<cd> plain = nearest(want, ns), undo = nearest(spectrum(P, ns), ns);
    double amp = 1.0;
    std::vector<cd> Xc(ns * 56);
    for (int round = 0; round < 4; round++) {
      double sum = 0;
      size_t cnt = 0;
      for (size_t i = 0; i < Xc.size(); i++) {
        Xc[i] = plain[i] - amp * undo[i] + amp * P[i];
        if (_w[i % 56] > 0.5 && !_pilot[i % 56]) sum += std::norm(Xc[i]), cnt++;
      }
      if (round < 3) amp = std::sqrt(sum / double(cnt)) / 0.75;
    }
    // the bits: soft values, Viterbi, and back to tones
    const size_t nbytes = (ns * kNdbps - 22) / 8;
    const std::vector<uint8_t> seq = scrambler(ns * kNdbps);
    std::vector<int> known;
    {
      std::vector<uint8_t> fixed(16, 0);
      for (uint8_t byte : kHeader)
        for (int k = 0; k < 8; k++) fixed.push_back((byte >> k) & 1);
      for (size_t i = 0; i < fixed.size(); i++) known.push_back(fixed[i] ^ seq[i]);
    }
    double best_err = 1e300;
    std::vector<uint8_t> best_bits;
    for (const double scale : _scales) {
      const double alpha = amp * 0.75 / scale;
      const std::vector<uint8_t> bits = bits_near(Xc, alpha, wanted, ns, known);
      double err = 0;
      if (_scales.size() > 1 || error_db) {
        const std::vector<cf> air = spectrum(tones_of(bits, P, alpha, ns), ns);
        double num = 0, den = 0;
        for (size_t i = 0; i < air.size(); i++) num += std::norm(air[i] - want[i]), den += std::norm(want[i]);
        err = 10 * std::log10(num / den);
      }
      if (err < best_err) best_err = err, best_bits = bits;
    }
    if (error_db) *error_db = best_err;
    std::vector<uint8_t> out(nbytes - 4 - 24, 0);
    for (size_t i = 24; i < nbytes - 4; i++) {
      uint8_t byte = 0;
      for (size_t k = 0; k < 8; k++) byte |= uint8_t(((best_bits[16 + i * 8 + k] ^ seq[16 + i * 8 + k]) & 1) << k);
      out[i - 24] = byte;
    }
    return out;
  }

 private:
  using cf = std::complex<float>;
  static constexpr size_t kRound = 512;  // symbols in the circle: a power of two above a frame's 474
  static constexpr double kFs = 20e6, kLambda = 0.02;  // kLambda: what a tone's own size costs, against the error
  static cf mul(cf a, cf b) { return {a.real() * b.real() - a.imag() * b.imag(), a.real() * b.imag() + a.imag() * b.real()}; }

  // A frequency k of the circle's kRound * 72 belongs to the small sum k % kRound; `_ks`: those in the band, sum by sum
  // (`_from`: where each begins).
  void prepare() const {
    const size_t len = kRound * kSym;
    _circle.resize(len);
    for (size_t i = 0; i < len; i++) _circle[i] = cf(float(std::cos(2 * kPi * double(i) / double(len))), float(-std::sin(2 * kPi * double(i) / double(len))));
    _from.assign(1, 0);
    for (size_t v = 0; v < kRound; v++) {
      for (size_t k = v; k < len; k += kRound)
        if (in_band(freq(k, len, kFs))) _ks.push_back(uint32_t(k));
      _from.push_back(_ks.size());
    }
    // what each tone gives at each of them: a symbol is 72 samples of it, 8 of them the prefix
    _tone.resize(_ks.size() * 56);
    std::vector<double> w(56, 0.0);
    for (size_t q = 0; q < _ks.size(); q++)
      for (size_t i = 0; i < 56; i++) {
        const double c = double(_bins[i]) / 64, step = 2 * kPi * (c - double(_ks[q]) / double(len));
        const cd z = std::polar(1.0, step), whole = std::abs(cd(1) - z) < 1e-9 ? cd(kSym) : (cd(1) - std::polar(1.0, step * kSym)) / (cd(1) - z);
        const cd g = whole * std::polar(0.125, -2 * kPi * c * kCp);
        _tone[q * 56 + i] = cf(g), w[i] += std::norm(g);
      }
    const double most = *std::max_element(w.begin(), w.end());
    _w = w;
    for (double &x : _w) x /= most;
    // each small sum's answer: S* (S S* + 72 lambda)^-1, S its rows of _tone without the pilots
    _answer.assign(_ks.size() * 56, cf(0, 0));
    for (size_t v = 0; v < kRound; v++) {
      const size_t at = _from[v], r = _from[v + 1] - at;
      std::vector<cd> m(r * r), inv(r * r, cd(0, 0));
      for (size_t a = 0; a < r; a++)
        for (size_t b = 0; b < r; b++) {
          cd sum = a == b ? cd(kSym * kLambda) : cd(0, 0);
          for (size_t i = 0; i < 56; i++)
            if (!_pilot[i]) sum += cd(_tone[(at + a) * 56 + i]) * std::conj(cd(_tone[(at + b) * 56 + i]));
          m[a * r + b] = sum;
        }
      for (size_t a = 0; a < r; a++) inv[a * r + a] = 1;
      for (size_t a = 0; a < r; a++) {  // (Gauss-Jordan: positive definite, so no pivoting)
        const cd d = cd(1) / m[a * r + a];
        for (size_t c = 0; c < r; c++) m[a * r + c] *= d, inv[a * r + c] *= d;
        for (size_t b = 0; b < r; b++) {
          if (b == a) continue;
          const cd f = m[b * r + a];
          for (size_t c = 0; c < r; c++) m[b * r + c] -= f * m[a * r + c], inv[b * r + c] -= f * inv[a * r + c];
        }
      }
      for (size_t b = 0; b < r; b++)
        for (size_t i = 0; i < 56; i++) {
          if (_pilot[i]) continue;
          cd sum(0, 0);
          for (size_t a = 0; a < r; a++) sum += std::conj(cd(_tone[(at + a) * 56 + i])) * inv[a * r + b];
          _answer[(at + b) * 56 + i] = cf(sum);
        }
    }
  }
  // A signal's spectrum at the band's frequencies (_ks): a transform over the symbols for each of their 72 samples,
  // then the sum over those.
  std::vector<cf> band_of(const std::vector<cd> &signal) const {
    const Fft over(kRound);
    std::vector<cf> rows(kRound * kSym);
    std::vector<cd> line(kRound);
    for (size_t n = 0; n < kSym; n++) {
      for (size_t s = 0; s < kRound; s++) line[s] = signal[s * kSym + n];
      over.forward(line);
      for (size_t v = 0; v < kRound; v++) rows[v * kSym + n] = cf(line[v]);
    }
    std::vector<cf> out(_ks.size());
    for (size_t v = 0; v < kRound; v++)
      for (size_t q = _from[v]; q < _from[v + 1]; q++) {
        cf sum(0, 0);
        for (size_t n = 0; n < kSym; n++) sum += mul(rows[v * kSym + n], _circle[size_t(_ks[q]) * n % _circle.size()]);
        out[q] = sum;
      }
    return out;
  }
  // The same for a frame of ns x 56 tones.
  std::vector<cf> spectrum(const std::vector<cd> &X, size_t ns) const {
    const Fft over(kRound);
    std::vector<cf> rows(kRound * 56);
    std::vector<cd> line(kRound);
    for (size_t i = 0; i < 56; i++) {
      std::fill(line.begin(), line.end(), cd(0, 0));
      for (size_t s = 0; s < ns; s++) line[s] = X[s * 56 + i];
      over.forward(line);
      for (size_t v = 0; v < kRound; v++) rows[v * 56 + i] = cf(line[v]);
    }
    std::vector<cf> out(_ks.size());
    for (size_t v = 0; v < kRound; v++)
      for (size_t q = _from[v]; q < _from[v + 1]; q++) {
        cf sum(0, 0);
        for (size_t i = 0; i < 56; i++) sum += mul(rows[v * 56 + i], _tone[q * 56 + i]);
        out[q] = sum;
      }
    return out;
  }
  // The data tones (ns x 56, the pilots' places 0) whose signal is nearest that spectrum.
  std::vector<cd> nearest(const std::vector<cf> &want, size_t ns) const {
    const Fft over(kRound);
    std::vector<cf> rows(kRound * 56, cf(0, 0));
    for (size_t v = 0; v < kRound; v++)
      for (size_t q = _from[v]; q < _from[v + 1]; q++)
        for (size_t i = 0; i < 56; i++) rows[v * 56 + i] += mul(_answer[q * 56 + i], want[q]);
    std::vector<cd> X(ns * 56), line(kRound);
    for (size_t i = 0; i < 56; i++) {
      if (_pilot[i]) continue;
      for (size_t v = 0; v < kRound; v++) line[v] = cd(rows[v * 56 + i]);
      over.inverse(line);
      for (size_t s = 0; s < ns; s++) X[s * 56 + i] = line[s];
    }
    return X;
  }
  static constexpr int kPuncture[10] = {1, 1, 1, 0, 0, 1, 1, 0, 0, 1};
  static double level(int bits) {  // of 64-QAM
    static const double kLevels[8] = {-7, -5, -1, -3, 7, 5, 1, 3};
    return kLevels[bits] / std::sqrt(42.0);
  }
  std::vector<uint8_t> bits_near(const std::vector<cd> &X, double alpha, size_t wanted, size_t ns, const std::vector<int> &known) const {
    std::vector<float> mother(ns * kNdbps * 2, 0.0f);
    float levels[8];
    for (int i = 0; i < 8; i++) levels[i] = float(level(i));
    size_t o = 0;
    for (size_t s = 0; s < ns; s++) {
      float llr[kNcbps] = {};
      for (int i = 0, j = 0; i < 56 && s < wanted; i++) {
        if (_pilot[i]) continue;
        const cd y = X[s * 56 + size_t(i)] / alpha;
        const float weight = float(_w[size_t(i)] + 0.003);
        for (int axis = 0; axis < 2; axis++) {
          const float part = float(axis == 0 ? y.real() : y.imag());
          float d[8];
          for (int lv = 0; lv < 8; lv++) d[lv] = (part - levels[lv]) * (part - levels[lv]);
          float *const to = &llr[j * 6 + axis * 3];
          to[0] = (std::min({d[4], d[5], d[6], d[7]}) - std::min({d[0], d[1], d[2], d[3]})) * weight;
          to[1] = (std::min({d[2], d[3], d[6], d[7]}) - std::min({d[0], d[1], d[4], d[5]})) * weight;
          to[2] = (std::min({d[1], d[3], d[5], d[7]}) - std::min({d[0], d[2], d[4], d[6]})) * weight;
        }
        j++;
      }
      for (int k = 0; k < kNcbps; k++) {
        while (!kPuncture[o % 10]) o++;
        mother[o++] = llr[_perm[k]];
      }
    }
    return viterbi(mother, known);
  }
  std::vector<cd> tones_of(const std::vector<uint8_t> &bits, const std::vector<cd> &P, double alpha, size_t ns) const {
    const std::vector<uint8_t> coded = encode(bits);
    std::vector<cd> X(ns * 56);
    size_t o = 0;
    for (size_t s = 0; s < ns; s++) {
      uint8_t sent[kNcbps];
      for (int k = 0; k < kNcbps; k++) {
        while (!kPuncture[o % 10]) o++;
        sent[_perm[k]] = coded[o++];
      }
      const uint8_t *v = sent;
      for (size_t i = 0; i < 56; i++) {
        if (_pilot[i]) {
          X[s * 56 + i] = P[s * 56 + i] * alpha;
        } else {
          X[s * 56 + i] = cd(level(v[0] * 4 + v[1] * 2 + v[2]), level(v[3] * 4 + v[4] * 2 + v[5])) * alpha;
          v += 6;
        }
      }
    }
    return X;
  }

  static constexpr int kCp = 8, kSym = 72, kNcbps = 312, kNdbps = 260;
  static constexpr uint8_t kHeader[24] = {0x40, 0, 0, 0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x02, 0x46,
                                          0x50, 0x56, 0, 1, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0, 0};
  bool in_band(double f) const { return f >= _lo - _off && f <= _hi - _off; }
  static double freq(size_t k, size_t n, double fs) {  // numpy's fftfreq
    const long kk = k < (n + 1) / 2 ? long(k) : long(k) - long(n);
    return double(kk) * fs / double(n);
  }
  static std::vector<uint8_t> scrambler(size_t n) {
    std::vector<uint8_t> s = {1, 1, 1, 1, 0, 0, 0};
    while (s.size() < n) s.push_back(s[s.size() - 7] ^ s[s.size() - 4]);
    s.resize(n);
    return s;
  }
  std::vector<uint8_t> encode(const std::vector<uint8_t> &bits) const {
    std::vector<uint8_t> out(2 * bits.size());
    unsigned reg = 0;
    for (size_t t = 0; t < bits.size(); t++) {
      const unsigned full = (unsigned(bits[t]) << 6) | reg;
      out[2 * t] = uint8_t(_outbit[full][0]), out[2 * t + 1] = uint8_t(_outbit[full][1]);
      reg = full >> 1;
    }
    return out;
  }
  std::vector<uint8_t> viterbi(const std::vector<float> &llr, const std::vector<int> &known) const {
    // State s comes from 2s and 2s + 1 (mod 64), with bit s >> 5: s and s + 32 have the same two before them. In arrays
    // of 32, which compilers do several at a time.
    const size_t T = llr.size() / 2;
    float sign[4][32][2];  // [bit * 2 + which one before][s % 32][coded bit]
    for (int bit = 0; bit < 2; bit++)
      for (int c = 0; c < 2; c++)
        for (int s = 0; s < 32; s++)
          for (int o = 0; o < 2; o++) sign[bit * 2 + c][s][o] = 1.0f - 2.0f * float(_outbit[(bit << 6) | (2 * s + c)][o]);
    float s0[4][32], s1[4][32];
    for (int i = 0; i < 4; i++)
      for (int s = 0; s < 32; s++) s0[i][s] = sign[i][s][0], s1[i][s] = sign[i][s][1];
    float m[64], even[32], odd[32];
    std::fill(m, m + 64, -1e9f);
    m[0] = 0;
    std::vector<uint8_t> back(T * 64);
    for (size_t t = 0; t < T; t++) {
      const float a = llr[2 * t], b = llr[2 * t + 1];
      for (int s = 0; s < 32; s++) even[s] = m[2 * s], odd[s] = m[2 * s + 1];
      for (int bit = 0; bit < 2; bit++) {
        const float *const e0 = s0[bit * 2], *const e1 = s1[bit * 2], *const o0 = s0[bit * 2 + 1], *const o1 = s1[bit * 2 + 1];
        float *const to = m + 32 * bit;
        uint8_t *const from = &back[t * 64 + size_t(32 * bit)];
        for (int s = 0; s < 32; s++) {
          const float c0 = even[s] + e0[s] * a + e1[s] * b, c1 = odd[s] + o0[s] * a + o1[s] * b;
          from[s] = c1 > c0;
          to[s] = c1 > c0 ? c1 : c0;
        }
      }
      if (t < known.size() && known[t] >= 0) std::fill(m + 32 * (1 - known[t]), m + 32 * (1 - known[t]) + 32, -1e9f);
      if ((t & 63) == 63) {  // (kept small: a float has 24 bits)
        float top = m[0];
        for (int s = 1; s < 64; s++) top = m[s] > top ? m[s] : top;
        for (int s = 0; s < 64; s++) m[s] -= top;
      }
    }
    int s = int(std::max_element(m, m + 64) - m);
    std::vector<uint8_t> bits(T);
    for (size_t t = T; t-- > 0;) {
      bits[t] = uint8_t(s >> 5);
      s = ((s << 1) & 63) | back[t * 64 + size_t(s)];
    }
    return bits;
  }
  double _lo, _hi, _off;
  mutable std::once_flag _once;
  mutable std::vector<double> _w;  // how much of each tone the band lets through
  mutable std::vector<cf> _circle, _tone, _answer;
  mutable std::vector<uint32_t> _ks;
  mutable std::vector<size_t> _from;
 public:
  std::vector<double> _scales = {0.6, 0.75, 0.9};
 private:
  int _used[56], _bins[56], _perm[kNcbps], _outbit[128][2];
  bool _pilot[56];
};

}  // namespace kp::reply
