// What the replies of a link say, in the order they say it: login, start video, width, keyframe. The order itself is in
// fpvos/solo.h, which needs a radio; here, the bytes of each step. Built by itself:
//   g++ -std=c++20 -O2 -pthread tests/link_order_tests.cpp -o link_order_tests
#include <cstdio>
#include "../fpvos/reply_make.h"

using namespace kp::packet;
static int failed = 0;
#define CHECK(x) (void)((x) || (failed++, std::printf("line %d: %s\n", __LINE__, #x)))

int main() {
  Report r;
  r.ground = {1, 2, 3, 4}, r.channel = 15;
  Read got;
  // logging in: state 1, no slot, no slot value; pairing only when asked for
  r.state = 1;
  Bytes p = packet_of(0, r);
  CHECK(p[kLead + kHeader + 4] == 0x21 && p[kLead + kHeader + 6] == 0 && read(p.data(), p.size(), got) && got.report.state == 1 && got.port == -1);
  r.pairing = true;
  p = packet_of(1, r);
  CHECK(p[kLead + kHeader + 4] == 0x61);
  // linked: state 2, slot 0, slot value 14
  r.state = 2, r.pairing = false;
  p = packet_of(2, r);
  CHECK(p[kLead + kHeader + 4] == 0x02 && p[kLead + kHeader + 6] == 14);
  // the camera's messages, against ones the goggles sent (no identity in them)
  CHECK(kp::reply::air_message(7, 0x28, {0}) == Bytes({0xfe, 0xa5, 0x27, 0x07, 0x20, 0x00, 0x28, 0x00, 0x00, 0x6a, 0xd1, 0xf1, 0x56}));
  CHECK(kp::reply::air_message(3, 0x28, {0}) == Bytes({0xfe, 0xa5, 0x23, 0x03, 0x20, 0x00, 0x28, 0x00, 0x00, 0xcc, 0x23, 0xe4, 0x41}));
  // start video, as run() says it where no picture has come, and in the packet that carries it
  const Bytes start = kp::reply::air_message(16, 0x28, {1});
  CHECK(start.size() == 13 && start[6] == 0x28 && start[7] == 1);
  p = packet_of(3, r, start, kAppPort);
  CHECK(read(p.data(), p.size(), got) && got.port == kAppPort && got.payload == start);
  // the width: the radio's own command 9 on port 0
  p = packet_of(4, r, radio_width(20), kRadioPort);
  CHECK(read(p.data(), p.size(), got) && got.port == kRadioPort && got.payload == Bytes({0x4a, 9, 1, 0x46, 4}));
  std::printf(failed ? "link order: %d FAILED\n" : "link order: passed\n", failed);
  return failed != 0;
}
