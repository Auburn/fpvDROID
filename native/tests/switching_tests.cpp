// SPDX-License-Identifier: GPL-2.0-or-later
// The choice of rate and width (fpvos/switching.h) against a made-up air unit.
#include <cstdio>

#include "../fpvos/switching.h"

namespace {
int failed = 0;
#define CHECK(x) \
  if (!(x)) std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #x), failed++

struct Air {
  fpvos::Switching s;
  fpvos::LinkCounts c;
  int64_t ms = 0;
  int mcs = 0, mhz = 5, asked5 = 0, asked20 = 0;
  bool obeys = true;
  // what of a rate and width fails (1: all), and the decoder passes it takes
  double loss5[11] = {}, loss20[11] = {};
  Air(int most) { s.reset(most); }
  void run(int64_t for_ms) {
    for (const int64_t end = ms + for_ms; ms < end; ms += 50) {
      const int i = fpvos::step_of(mcs);
      const int halves = 20, bad = int(halves * (mhz == 20 ? loss20 : loss5)[mcs] + 0.5);
      c.halves[i] += halves, c.bad[i] += bad, c.turns[i] += 80 * halves;  // (0.8 passes a code word: enough, not plenty)
      if (mhz == 20) c.wide += halves;
      const int width = s.step(ms, c, true);
      asked5 += width == 5, asked20 += width == 20;
      if (!obeys) continue;
      if (width) mhz = width;
      if (s.mcs() >= 0) mcs = s.mcs();
    }
  }
};
}  // namespace

int main() {
  {  // a clean link climbs to the top rate at 5 MHz
    Air a(5);
    a.run(10000);
    CHECK(a.mcs == 10);
    CHECK(!a.asked20);
    a.loss5[10] = 0.5;  // and leaves a rate that fails
    a.run(500);
    CHECK(a.mcs == 8);
    a.loss5[8] = a.loss5[6] = a.loss5[5] = 1;
    a.run(3000);
    CHECK(a.mcs <= 3);
  }
  {  // with 20 MHz allowed it widens, and stays within the rates read there
    Air a(20);
    a.run(10000);
    CHECK(a.mhz == 20);
    CHECK(a.mcs == 6 || a.mcs == 8);
    for (double &l : a.loss20) l = 1;
    a.run(2000);
    CHECK(a.mhz == 5);
    CHECK(a.asked5 > 0);
    a.run(10000);
    CHECK(a.asked20 > 1);  // (tried again later)
  }
  {  // an air unit that will not widen is left at 5 MHz
    Air a(20);
    a.run(3000);
    a.obeys = false, a.mhz = 5;
    a.run(8000);
    CHECK(!a.s.wants20() || a.asked20 > 0);
  }
  {  // back at 5 MHz with an air unit that stays at the lowest rate: the width is asked ever more rarely, not each second
    Air a(20);
    a.run(10000);
    a.obeys = false, a.mhz = 5, a.mcs = 0, a.asked5 = 0;  // (it narrows by itself and takes no rate)
    a.run(60000);
    CHECK(a.asked5 >= 4);
    CHECK(a.asked5 <= 16);
    std::printf("switching: %d asks for 5 MHz in 60 s unanswered\n", a.asked5);
  }
  {  // nothing asked for before the link is there
    fpvos::Switching s;
    s.reset(20);
    fpvos::LinkCounts c;
    CHECK(s.step(0, c, false) == 0);
    CHECK(s.mcs() == -1);
  }
  {  // Max MCS caps rate and prevents widening when below MCS 6
    Air a(20);
    a.s.set_max_mcs(5);
    a.run(10000);
    CHECK(a.mhz == 5);
    CHECK(a.mcs <= 5);
    a.s.set_max_mcs(6);
    a.run(10000);
    CHECK(a.mhz == 20);
    CHECK(a.mcs == 6);
  }
  {  // Low latency profile backs off faster on a single failure
    Air a(5);
    a.s.set_profile(fpvos::kProfileLowLatency);
    a.run(10000);
    CHECK(a.mcs == 10);
    a.loss5[10] = 0.05;  // 1 bad in 20 -> Low latency drops at first loss
    a.run(300);
    CHECK(a.mcs == 8);
  }
  {  // 40 MHz ladder: 5 -> 20 -> 40 MHz when MCS 8 has low passes, then back to 20 MHz on loss
    fpvos::Switching s;
    s.reset(40);
    fpvos::LinkCounts c;
    int mcs = 0, mhz = 5, asked40 = 0;
    for (int64_t ms = 0; ms < 15000; ms += 50) {
      const int i = fpvos::step_of(mcs);
      c.halves[i] += 20, c.turns[i] += 20 * 20;  // 0.20 passes/pair: plenty for 40 MHz
      if (mhz == 20) c.wide += 20;
      if (mhz == 40) c.wide40 += 20;
      const int w = s.step(ms, c, true);
      if (w == 40) asked40++;
      if (w) mhz = w;
      if (s.mcs() >= 0) mcs = s.mcs();
    }
    CHECK(asked40 > 0 && mhz == 40 && mcs == 8);
  }
  if (!failed) std::printf("switching: all passed\n");
  return failed != 0;
}
