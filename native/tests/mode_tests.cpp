// The air unit's video modes: read from its info message (ar8030/osd.h), asked for with a command (fpvos/commands.h).
// The message is written after kestrel-air's "key=value" lines. A real one is longer than a packet: the rest comes in
// the next packet.
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "../ar8030/osd.h"
#include "../fpvos/commands.h"

static int failures = 0;
static void check(bool ok, const char *what) {
  if (!ok) failures++, std::printf("FAIL %s\n", what);
}

int main() {
  const std::string text = "model=P1\nmodes=1920x1080@60,1280x720@60\nfov=1280x720@60:100\n";
  std::vector<uint8_t> d = {0xfe, 0xa5, 0, 0, uint8_t((text.size() * 16) & 255), uint8_t(text.size() * 16 >> 8), 0x50};
  d.insert(d.end(), text.begin(), text.end());
  d.insert(d.end(), 4, 0);
  ar8030::Osd osd;
  osd.push(d.data(), d.size());
  check(osd.air().modes == "1920x1080@60,1280x720@60", "modes");
  check(osd.air().info == text, "info");
  ar8030::Osd cut;
  cut.push(d.data(), 12);
  check(cut.air().modes.empty(), "a cut message");

  ar8030::Osd two;
  two.push(d.data(), 30);
  check(two.air().modes.empty(), "half a message");
  two.push(d.data() + 30, d.size() - 30);
  check(two.air().modes == "1920x1080@60,1280x720@60", "a message in two packets");

  kp::reply::Command c;
  check(kp::reply::command_of("res1280x720x60", c), "command");
  std::printf("mode_tests: %d failures\n", failures);
  return failures != 0;
}
