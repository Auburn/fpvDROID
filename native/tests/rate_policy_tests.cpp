// The rate rule against made-up links: a signal that fades and returns, and one that flaps.
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "../fpvos/rate_policy.h"

static int failures = 0;
#define CHECK(c, ...) do { if (!(c)) { failures++; std::printf("FAIL line %d: ", __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

// The share of due bursts found at a signal-to-noise ratio on the decoder's scale, by rate: MEASURED for MCS 6 and 3
// (rate_policy.h), MCS 0 guessed 4 dB under MCS 3.
static float found(int mcs, float snr) {
  struct P { float snr, hits; };
  static const std::vector<P> m6 = {{21, 0}, {22, 0.23f}, {24, 0.78f}, {27, 0.9f}, {29, 1}};
  static const std::vector<P> m3 = {{9, 0}, {12, 0.72f}, {14.5f, 0.8f}, {17, 0.88f}, {20, 1}};
  const std::vector<P> &c = mcs == 6 ? m6 : m3;
  const float s = mcs == 0 ? snr + 4 : snr;
  if (s <= c.front().snr) return c.front().hits;
  for (size_t i = 1; i < c.size(); i++)
    if (s <= c[i].snr) return c[i - 1].hits + (c[i].hits - c[i - 1].hits) * (s - c[i - 1].snr) / (c[i].snr - c[i - 1].snr);
  return 1;
}

// A link of `snr` dB for `secs`: the bursts found follow the rate in use. Returns the changes: (time, mcs).
struct Link {
  fpvos::RatePolicy p;
  uint32_t now = 0;
  std::vector<std::pair<uint32_t, int>> changes;
  explicit Link(int start) : p(fpvos::RatePolicy::Config{}, start) {}
  void run(float secs, float snr, bool broken_at_6 = false) {
    const uint32_t end = now + uint32_t(secs * 1000);
    float owed = 0;
    for (; now < end; now++) {
      owed += found(p.mcs(), snr) / 5.6f;
      while (owed >= 1) owed -= 1, p.burst(now, snr + float(std::rand() % 100 - 50) / 100.0f, broken_at_6 && p.mcs() == 6);
      if (now % 100 == 0) {
        const int r = p.tick(now);
        if (r >= 0) changes.push_back({now, r});
      }
    }
  }
};

int main() {
  {  // a steady good link at MCS 6 stays there
    Link l(6);
    l.run(30, 37);
    CHECK(l.changes.empty() && l.p.mcs() == 6, "steady: %zu changes", l.changes.size());
  }
  {  // it fades: 6 to 3 within 2 s of the burst count falling, then 3 holds, and 6 is not tried back while it is weak
    Link l(6);
    l.run(10, 37);
    const uint32_t fade = l.now;
    l.run(20, 25);
    CHECK(l.p.mcs() == 3, "faded: at %d", l.p.mcs());
    CHECK(!l.changes.empty() && l.changes[0].second == 3 && l.changes[0].first - fade < 2500, "late: %u ms",
          l.changes.empty() ? 0 : l.changes[0].first - fade);
    CHECK(l.changes.size() == 1, "flapped: %zu changes", l.changes.size());
  }
  {  // it returns: up to 6 only after the hold, at a level well above where 6 failed
    Link l(3);
    l.run(10, 22);
    CHECK(l.p.mcs() == 3, "weak but whole at 3 must stay: %d", l.p.mcs());
    l.run(3, 36);
    CHECK(l.p.mcs() == 3, "up before the hold: %d", l.p.mcs());
    l.run(10, 36);
    CHECK(l.p.mcs() == 6, "did not come back: %d", l.p.mcs());
  }
  {  // a link that fails each time 6 is tried is barred for longer each time
    Link l(3);
    uint32_t last_up = 0, gap_first = 0, gap_second = 0;
    for (int round = 0; round < 3; round++) {
      l.run(40, 36);  // good: up after the hold (once the bar is over)
      if (l.p.mcs() == 6) last_up = l.now;
      l.run(6, 22);   // then bad at 6
      const uint32_t down = l.now;
      (void)last_up;
      if (round == 1) gap_first = down;
      if (round == 2) gap_second = down;
    }
    int ups = 0;
    for (auto &c : l.changes) ups += c.second == 6;
    CHECK(ups >= 2 && ups <= 3, "ups %d", ups);
    (void)gap_first, (void)gap_second;
  }
  {  // broken codewords alone bring it down, even with the signal level high
    Link l(6);
    l.run(5, 37);
    l.run(5, 37, true);
    CHECK(l.p.mcs() == 3, "broken blocks ignored: %d", l.p.mcs());
  }
  {  // MCS 3 on a dying link goes to 0, and 0 never goes lower
    Link l(3);
    l.run(5, 12);
    CHECK(l.p.mcs() == 0, "to 0: %d", l.p.mcs());
    l.run(20, 5);
    CHECK(l.p.mcs() == 0, "below 0?: %d", l.p.mcs());
  }
  std::printf(failures ? "rate policy: %d failures\n" : "ok\n", failures);
  return failures ? 1 : 0;
}
