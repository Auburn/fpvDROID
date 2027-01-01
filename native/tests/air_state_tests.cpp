// SPDX-License-Identifier: GPL-2.0-or-later
// The air unit's control message and what follows from it (fpvos/air_state.h), on made-up messages.
#include <cstdio>
#include <vector>

#include "air_state.h"
#include "bind_state.h"
#include "commands.h"
#include "packet.h"

namespace {

int failures = 0;
void check(bool ok, const char *what) {
  if (!ok) std::printf("FAIL: %s\n", what), failures++;
}

const fpvos::Id kUs{1, 2, 3, 4}, kOther{9, 9, 9, 9}, kAir{5, 6, 7, 8};

// slot: 1 no link, 5 taken. allowed: the receivers it serves (with no link). taken: the receiver it has taken.
std::vector<uint8_t> message(int slot, bool pairing, const fpvos::Id *allowed, const fpvos::Id *taken) {
  std::vector<uint8_t> m(48, 0);
  std::memcpy(&m[8], kAir.data(), 4);
  m[12] = uint8_t(slot | (pairing ? 8 : 0));
  if (allowed) m[28] = 4, m[32] = 1, std::memcpy(&m[33], allowed->data(), 4);
  if (taken) m[28] = 1, m[32] = 1, std::memcpy(&m[35], taken->data(), 4);
  m[0] = uint8_t(m.size());
  m[2] = fpvos::control_crc(m.data(), m[0]);
  return m;
}

fpvos::AirSays read(const std::vector<uint8_t> &m) {
  fpvos::AirSays s;
  check(fpvos::read_control(m.data(), m.size(), kUs, s), "a whole message is read");
  return s;
}

}  // namespace

int main() {
  using Event = fpvos::AirState::Event;
  const auto login = message(1, false, &kUs, nullptr), taken = message(5, false, nullptr, &kUs);
  {
    auto bad = login;
    bad[13] ^= 1;
    fpvos::AirSays s;
    check(!fpvos::read_control(bad.data(), bad.size(), kUs, s), "a damaged message is refused");
    check(!fpvos::read_control(login.data(), 31, kUs, s), "a short one too");
  }
  check(read(login).free && read(login).serves_us, "no link, and we are served");
  check(read(taken).took_us && !read(taken).free, "taken");
  check(!read(message(5, false, nullptr, &kOther)).took_us, "another receiver taken is not us");
  {
    fpvos::AirState a;
    a.us = kUs;
    check(a.heard(read(login)) == Event::Login, "login");
    check(a.heard(read(login)) == Event::None, "said once");
    check(a.heard(read(taken)) == Event::Taken, "taken");
    check(a.heard(read(login)) == Event::Login, "login again after a drop");
  }
  {
    fpvos::AirState a;
    a.us = kUs;
    check(a.heard(read(message(1, false, &kOther, nullptr))) == Event::None && a.foreign, "bound to another");
    check(a.heard(read(message(1, true, nullptr, nullptr))) == Event::None && !a.login, "pairing is not for us unless binding");
    a.binding = true;
    check(a.heard(read(message(1, true, nullptr, nullptr))) == Event::Login, "binding: a pairing air unit");
    check(a.heard(read(taken)) == Event::Taken && !a.binding, "binding ends with it taking us");
  }
  {  // 120 s bind window + 6 s Ok/Failed result hold (bind_state.h)
    fpvos::BindControl b;
    check(b.state == fpvos::BindState::Idle && b.left_s(0) == 0, "bind starts idle");
    b.open(1000);
    check(b.state == fpvos::BindState::Running && b.left_s(1000) == 120 && b.left_s(61000) == 60, "120 s window");
    check(!b.step(120999) && b.state == fpvos::BindState::Running, "still running before 120 s");
    check(b.step(121000) && b.state == fpvos::BindState::Failed, "times out at 120 s");
    b.step(126999);
    check(b.state == fpvos::BindState::Failed, "failed held for 6 s");
    b.step(127000);
    check(b.state == fpvos::BindState::Idle, "returns to idle after 6 s");
    b.open(200000);
    b.done(205000);
    check(b.state == fpvos::BindState::Ok && b.left_s(205000) == 0, "done transitions to Ok");
    b.step(211000);
    check(b.state == fpvos::BindState::Idle, "Ok clears after 6 s");
  }
  {  // the settings command: the reported settings, the time and the power, in a packet an air unit accepts
    uint8_t reported[49];
    for (int i = 0; i < 49; i++) reported[i] = uint8_t(100 + i);
    const auto c = kp::reply::settings_command(reported, 0x04030201, 0x08070605, 200);
    check(c.code == 0x10 && c.payload.size() == 59, "its number and length");
    check(c.payload[1] == 1 && c.payload[4] == 4 && c.payload[5] == 5 && c.payload[45] == 200, "time and power");
    check(c.payload[9] == 109 && c.payload[27] == 127 && c.payload[47] == 147 && c.payload[55] == 48, "settings and stock values");
    kp::packet::Report r;
    const std::vector<uint8_t> message(c.payload.size() + 11, 0x5a);  // (the message around it is 11 bytes)
    const auto p = kp::packet::packet_of(17, r, message);
    kp::packet::Read got;
    check(p.size() <= 142 && kp::packet::read(p.data(), p.size(), got) && got.payload == message, "it fits one reply");
  }
  if (!failures) std::printf("air_state ok\n");
  return failures ? 1 : 0;
}
