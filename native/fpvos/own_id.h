// SPDX-License-Identifier: GPL-2.0-only
// The frames of the replies to an air unit, built from their packets (reply_make.h): the join (a pairing's replies, then
// the link's plain ones), the pairing with a new receiver, and commands. Every reply names the receiver: an air unit
// binds to the 4-byte identity in the pairing replies and keeps one.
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
using Bits = std::vector<std::vector<uint8_t>>;  // replies, 3024 bits each

// Threads to build so many frames on: few, for the picture is received meanwhile and must not wait (a frame takes about
// 25 ms of a PC's core).
inline unsigned builders(size_t frames) {
  return std::min(frames > 8 ? 4u : 2u, std::max(1u, std::thread::hardware_concurrency() / 2));
}

// The frames of `replies` for `off` (FrameMaker), of `body` bytes each. False: not all could be made.
inline bool make_bodies(const Tables &T, const Bits &replies, double off, size_t body, std::vector<std::vector<uint8_t>> &made) {
  if (replies.empty() || T.training < 0) return false;
  FrameMaker maker(kBandLow, kBandHigh, off);
  maker._scales = {0.75};  // (one pass: all read back the same, and a phone has time)
  made.assign(replies.size(), {});
  std::atomic<size_t> next{0};
  const auto work = [&] {
    for (size_t k; (k = next++) < made.size();)
      if (const auto burst = burst_of(replies[k], T.training); !burst.empty()) made[k] = maker.make(burst);
  };
  std::vector<std::thread> threads;
  for (unsigned i = 1; i < builders(made.size()); i++) threads.emplace_back(work);
  work();
  for (auto &t : threads) t.join();
  return std::all_of(made.begin(), made.end(), [body](const std::vector<uint8_t> &m) { return m.size() == body; });
}

// ---- the pairing ----
// What the goggles send while an air unit has no ground (join), and while it looks for a new one (bind): the report of a
// ground that has found it, its login's acknowledgement, the request for a key frame, then plain reports of a link.
struct Pairing {
  Bits replies;
  std::vector<uint8_t> at;  // which reply goes in each frame of the set, in turn
};
inline Pairing pairing(bool bind, const Identity &ground, int mhz) {
  Pairing out;
  const int channel = channel_index(mhz);
  if (channel < 0) return out;
  const header::Control none = header::none(), ask = header::rate(-1, true), said = header::rate(-1, false);
  header::Control empty{};
  empty[0] = header::checksum(empty);
  const int replies = bind ? 21 : 22;
  for (int i = 0; i < replies; i++) {
    packet::Report r;
    r.ground = ground, r.channel = channel, r.pairing = bind;
    r.state = i < (bind ? 4 : 7) ? 1 : 2;
    int sequence = i;
    if (!bind) {
      static constexpr int kSequence[7] = {9, 11, 10, 12, 13, 14, 15};
      sequence = i < 7 ? kSequence[i] : i == 7 ? 16 : i + 11;
    }
    packet::Bytes payload;
    int port = packet::kAppPort;
    if (i == (bind ? 4 : 7)) payload = packet::login_ack(), port = packet::kRadioPort;
    else if (bind ? i == 5 : i >= 8 && i < 16) {  // (the app asks what the air unit is set to, one request a reply)
      const std::vector<uint8_t> m = air_message(bind ? 1 : i - 7, 0x20, {1});
      payload.assign(m.begin(), m.end());
    }
    header::Control control = none;
    if (bind) {
      if (i == 0 || i == 2 || i == 12) control = empty;
      else if (i >= 13 && i <= 15) control = ask;
      else if (i == 16 || i >= 18) control = said;
    } else {
      if (i < 6) control = header::Control{};
      else if (i == 13) control = empty;
      else if (i >= 14 && i <= 16) control = ask;
      else if (i == 17 || i >= 19) control = said;
    }
    out.replies.push_back(bits_of_pairing(packet::packet_of(sequence, r, payload, port), control));
  }
  if (bind) {
    for (int i = 0; i < 21; i++) out.at.push_back(uint8_t(i));
    out.at.push_back(20);
  } else {
    out.at = {0, 0,  0,  0,  1,  2,  1,  2,  1,  2,  1,  1,  3,  3,  4,  4,  3,  4,  4,  5,
              6, 7,  8,  9,  10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 21};
  }
  return out;
}

// ---- the link's replies ----
// With nothing to say: the ground's report, which keeps the link (an air unit drops a ground whose reports it has not
// heard for a second, and other grounds' do not count). One for each place (join_control).
// control: what their headers say, for all of them (a rate asked for); else join_control by their place.
inline Bits plain_replies(const Tables &T, const Identity &ground, int mhz, const header::Control *control = nullptr) {
  Bits out;
  packet::Report r;
  r.ground = ground, r.channel = channel_index(mhz);
  if (r.channel < 0) return out;
  for (size_t k = 0; k < kPlaces; k++) out.push_back(bits_of_packet(T, packet::packet_of(sequence_of(k), r), k, control));
  return out;
}
// The order of their places in a join, after its pairing: MCS 3 is asked for from the 542nd frame on, 5 from the 666th,
// 6 from the 809th.
constexpr size_t kPlainFrames = 923;
inline size_t place_of(size_t i) {
  return i < 541 ? i % 29 : i < 665 ? 29 + (i - 541) % 21 : i < 808 ? 50 + (i - 665) % 18 : 68 + (i - 808) % 14;
}
inline bool put_plain(const Tables &T, const Identity &ground, int mhz, double off, size_t body, std::vector<uint8_t> &frames,
                      const header::Control *control = nullptr) {
  std::vector<std::vector<uint8_t>> made;
  if (!make_bodies(T, plain_replies(T, ground, mhz, control), off, body, made)) return false;
  frames.clear();
  for (const auto &m : made) frames.insert(frames.end(), m.begin(), m.end());
  return true;
}

// The join on `mhz`: 37 frames of the pairing, then kPlainFrames of plain replies.
inline bool put_join(const Tables &T, const Identity &ground, int mhz, double off, size_t body, std::vector<uint8_t> &frames) {
  const Pairing p = pairing(false, ground, mhz);
  Bits all = p.replies;
  const Bits plain = plain_replies(T, ground, mhz);
  if (all.empty() || plain.empty()) return false;
  all.insert(all.end(), plain.begin(), plain.end());
  std::vector<std::vector<uint8_t>> made;
  if (!make_bodies(T, all, off, body, made)) return false;
  frames.clear();
  for (uint8_t k : p.at) frames.insert(frames.end(), made[k].begin(), made[k].end());
  for (size_t i = 0; i < kPlainFrames; i++) {
    const auto &m = made[p.replies.size() + place_of(i)];
    frames.insert(frames.end(), m.begin(), m.end());
  }
  return true;
}

// The pairing with a new receiver, to be sent round and round while the air unit's bind button has it listening.
inline bool put_bind(const Tables &T, const Identity &ground, int mhz, double off, size_t body, std::vector<uint8_t> &frames) {
  const Pairing p = pairing(true, ground, mhz);
  std::vector<std::vector<uint8_t>> made;
  if (!make_bodies(T, p.replies, off, body, made)) return false;
  frames.clear();
  for (uint8_t k : p.at) frames.insert(frames.end(), made[k].begin(), made[k].end());
  return true;
}

// A command: the same reply with a payload, under `copies` sequence numbers that follow each other (the air unit's radio
// tells a repeated packet by its number). `from`: which of the places' numbers to begin at.
inline bool put_command(const Tables &T, const Identity &ground, int mhz, double off, size_t body, int port,
                        const std::vector<uint8_t> &payload, size_t from, size_t copies, std::vector<uint8_t> &frames) {
  packet::Report r;
  r.ground = ground, r.channel = channel_index(mhz);
  if (r.channel < 0 || payload.empty() || kPlaces < copies) return false;
  const header::Control none = header::none();  // (a command asks for no rate: that is the plain replies' to say)
  Bits replies;
  for (size_t i = 0; i < copies; i++) {
    const size_t k = (from + i) % kPlaces;
    replies.push_back(bits_of_packet(T, packet::packet_of(sequence_of(k), r, payload, port), k, &none));
  }
  std::vector<std::vector<uint8_t>> made;
  if (!make_bodies(T, replies, off, body, made)) return false;
  frames.clear();
  for (const auto &m : made) frames.insert(frames.end(), m.begin(), m.end());
  return true;
}

}  // namespace kp::reply
