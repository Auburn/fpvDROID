// SPDX-License-Identifier: GPL-2.0-only
// The app's own receiver ID. An air unit binds to the 4-byte identity in the pairing replies and keeps one,
// and every reply names it (packet.h). The recorded pairing replies are made over with ours, here, and put in the goggles' places.
#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <string>
#include <thread>
#include <vector>

#include "reply_make.h"

namespace kp::reply {

using Identity = packet::Identity;
constexpr int kRecordedMhz = 5839;

// own/<name>.u8, .msg, .at: each distinct pairing reply's 3024 bits, whether it carries a message, and where in a set of
// reply frames it is sent (pairs: position, reply).
struct PairSet {
  std::vector<uint8_t> bits, msg;
  std::vector<uint16_t> at;
  bool load(const std::string &dir, const std::string &name) {
    const auto read = [&](const char *end, auto &v) {
      v.clear();
      FILE *f = std::fopen((dir + name + end).c_str(), "rb");
      if (!f) return false;
      typename std::decay_t<decltype(v)>::value_type x;
      while (std::fread(&x, sizeof x, 1, f) == 1) v.push_back(x);
      std::fclose(f);
      return !v.empty();
    };
    bool ok = read(".u8", bits) && read(".msg", msg) && read(".at", at) && bits.size() == msg.size() * 3024 && !(at.size() & 1);
    for (size_t i = 1; ok && i < at.size(); i += 2) ok = at[i] < msg.size();
    return ok;
  }
};

// Threads to build so many frames on: few, for the picture is received meanwhile and must not wait (a frame takes about
// 25 ms of a PC's core).
inline unsigned builders(size_t frames) {
  return std::min(frames > 8 ? 4u : 2u, std::max(1u, std::thread::hardware_concurrency() / 2));
}

// The set's replies with the identity `id`, naming the channel `mhz`, as frames for `off` (FrameMaker), written into
// `frames` (of `body` bytes each) at their places; `frames` grows to hold them. False: nothing was written.
inline bool put_identity(const Tables &T, const PairSet &set, const Identity &recorded_id, const Identity &id, int mhz, double off, size_t body,
                         std::vector<uint8_t> &frames) {
  const int channel = channel_index(mhz), recorded = channel_index(kRecordedMhz);
  if (channel < 0 || set.msg.empty()) return false;
  uint8_t change[16] = {};
  change[5] = uint8_t(channel ^ recorded);
  for (int i = 0; i < 4; i++) change[8 + i] = uint8_t(id[size_t(i)] ^ recorded_id[size_t(i)]);
  FrameMaker maker(T.meta.at("lo"), T.meta.at("hi"), off);
  // (fewer passes than for the other replies: these are sent twice over, and all read back the same; a phone has time)
  maker._scales = {0.75};
  std::vector<std::vector<uint8_t>> made(set.msg.size());
  std::atomic<size_t> next{0};
  const auto work = [&] {
    for (size_t k; (k = next++) < made.size();) {
      std::vector<uint8_t> bits(set.bits.begin() + long(k * 3024), set.bits.begin() + long((k + 1) * 3024));
      if (change_pairing(T, bits, change, set.msg[k] != 0)) made[k] = maker.make(burst_of(T, bits));
    }
  };
  std::vector<std::thread> threads;
  for (unsigned i = 1; i < builders(made.size()); i++) threads.emplace_back(work);
  work();
  for (auto &t : threads) t.join();
  for (const auto &m : made)
    if (m.size() != body) return false;
  for (size_t i = 0; i < set.at.size(); i += 2) {
    const size_t end = (size_t(set.at[i]) + 1) * body;
    if (frames.size() < end) frames.resize(end);
    std::copy(made[set.at[i + 1]].begin(), made[set.at[i + 1]].end(), frames.begin() + long(end - body));
  }
  return true;
}

// ---- replies built from their packets (packet.h) ----
// A frame for each of `packets` (its frame header: the one of the same place in `header`, see join_control), for `off`, one after
// the other in `frames`. False: nothing was written.
inline bool make_frames(const Tables &T, const std::vector<std::vector<uint8_t>> &packets, const std::vector<size_t> &header, double off,
                        size_t body, std::vector<uint8_t> &frames, const header::Control *control = nullptr) {
  if (packets.empty() || packets.size() != header.size()) return false;
  FrameMaker maker(T.meta.at("lo"), T.meta.at("hi"), off);
  maker._scales = {0.75};  // (as for the pairing replies)
  std::vector<std::vector<uint8_t>> made(packets.size());
  std::atomic<size_t> next{0};
  const auto work = [&] {
    for (size_t k; (k = next++) < made.size();)
      if (const std::vector<uint8_t> bits = bits_of_packet(T, packets[k], header[k], control); !bits.empty()) made[k] = maker.make(burst_of(T, bits));
  };
  std::vector<std::thread> threads;
  for (unsigned i = 1; i < builders(made.size()); i++) threads.emplace_back(work);
  work();
  for (auto &t : threads) t.join();
  for (const auto &m : made)
    if (m.size() != body) return false;
  frames.clear();
  for (const auto &m : made) frames.insert(frames.end(), m.begin(), m.end());
  return true;
}

// The link's replies with nothing to say: the ground's report, which keeps the link (an air unit drops a ground whose
// reports it has not heard for a second, and other grounds' do not count). One for each sequence number there is a
// header area for, in their order.
// control: what their headers say, for all of them (a rate asked for); else join_control by their place.
inline bool put_plain(const Tables &T, const Identity &ground, int mhz, double off, size_t body, std::vector<uint8_t> &frames,
                      const header::Control *control = nullptr) {
  packet::Report r;
  r.ground = ground, r.channel = channel_index(mhz);
  if (r.channel < 0) return false;
  std::vector<std::vector<uint8_t>> packets;
  std::vector<size_t> header;
  for (size_t k = 0; k < T.header_seq.size(); k++) packets.push_back(packet::packet_of(T.header_seq[k], r)), header.push_back(k);
  return make_frames(T, packets, header, off, body, frames, control);
}

// A command: the same reply with a payload, under `copies` sequence numbers that follow each other (the air unit's radio
// tells a repeated packet by its number). `from`: which of the header areas' numbers to begin at.
inline bool put_command(const Tables &T, const Identity &ground, int mhz, double off, size_t body, int port, const std::vector<uint8_t> &payload,
                        size_t from, size_t copies, std::vector<uint8_t> &frames) {
  packet::Report r;
  r.ground = ground, r.channel = channel_index(mhz);
  const size_t n = T.header_seq.size();
  if (r.channel < 0 || payload.empty() || n < copies) return false;
  std::vector<std::vector<uint8_t>> packets;
  std::vector<size_t> header;
  for (size_t i = 0; i < copies; i++) {
    const size_t k = (from + i) % n;
    packets.push_back(packet::packet_of(T.header_seq[k], r, payload, port)), header.push_back(k);
  }
  const header::Control none = header::none();  // (a command asks for no rate: that is the plain replies' to say)
  return make_frames(T, packets, header, off, body, frames, &none);
}

}  // namespace kp::reply
