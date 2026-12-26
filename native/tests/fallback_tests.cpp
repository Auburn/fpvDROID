// kp_fallback_tests: when lost blocks take a watch from 40 to 20 MS/s (FallbackPolicy by LostBlocksRule,
// radio/fallback_policy.h), on the losses of the phones' own watches as their logs have them, and case by case (ctest:
// "fallback"). Plain checks, as in radio_tests.cpp; a failed one prints its line on stdout, and the policy's log lines
// (stderr) are shown only with KP_FALLBACK_TESTS_LOG set. It prints when each phone's watch falls back.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <vector>

#include "fallback_policy.h"
#include "log.h"

using namespace kp;

static int g_checks = 0, g_failed = 0;
#define CHECK(c)                                                         \
  do {                                                                   \
    g_checks++;                                                          \
    if (!(c)) {                                                          \
      g_failed++;                                                        \
      std::printf("%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c);  \
    }                                                                    \
  } while (0)

using FP = FallbackPolicy;
using Rule = LostBlocksRule;

// Blocks lost at one go, ms after the watch began.
struct Loss {
  int64_t ms;
  unsigned blocks;
};
using Losses = std::vector<Loss>;

static uint64_t lost_by(const Losses &l, int64_t ms) {
  uint64_t n = 0;
  for (const Loss &x : l)
    if (x.ms <= ms) n += x.blocks;
  return n;
}

static std::string g_logged;  // FallbackPolicy's last log line
static int g_unseen = 0;       // ... and how many in the last watch said that there was no picture
static bool always(int64_t) { return true; }

// When FallbackPolicy falls back on these losses (-1: not by end_ms), fed as the radio feeds it in a watch at 40 MS/s that
// may fall back. Its log has a line for each spell, by which a phone's log is read: that it falls back, that the spell is of
// the watch's first 10 s, or that it was let pass and another within 40 s will not be; or, once, that there is no picture.
// picture: whether there is one, by the ms.
static int64_t falls(const Losses &l, int64_t end_ms, const std::function<bool(int64_t)> &picture = always) {
  FP p;
  p.watch_started(0);
  g_unseen = 0;
  int64_t let_pass = -1;  // when the last one was
  for (int64_t t = 0; t <= end_ms + FP::kPollMs; t += FP::kPollMs) {
    g_logged.clear();
    const bool fell = p.poll_due(t) && p.blocks_lost(t, 40e6, lost_by(l, t), 0.0, picture(t));
    CHECK(p.active() == fell);
    const auto says = [](const char *words) { return g_logged.find(words) != std::string::npos; };
    const bool noted = says("first 10 s"), passed = says("let pass"), unseen = says("no picture");
    g_unseen += unseen;
    CHECK(g_logged.empty() || g_logged.find("radio: 40 MS/s lost ") == 0);
    CHECK(says("watching at 20 MS/s") == fell && fell + noted + passed + unseen == !g_logged.empty());
    CHECK(!passed || (t >= FP::kGraceMs && (let_pass < 0 || t - let_pass > Rule::kAgainMs)));
    if (passed) let_pass = t;
    if (fell) return t;
  }
  return -1;
}

// ------------------------------------------------------------------------- the phones' watches

// A watch at 40 MS/s from a phone's log: every go of lost blocks until the app fell back or the watch ended. The
// times are the log's (the stream's own lines and the decoder's re-phases); the sizes are the stream's counts
// where it logged them, and else what the re-phase says (a hole of N banks moves the line grid by N x 204.8 us,
// which names N up to a multiple of 9 on NTSC) with the status line's totals every 5 s to settle it.
struct Watch {
  const char *name;
  Losses lost;
  int64_t fell_ms;  // when the app of the time fell back, by its log, on any kDrops blocks (-1: it did not)
  int64_t end_ms;   // how far the log goes at 40 MS/s
  bool kept_up;     // what the rule is to make of it: falls back there too, or lets it pass
};

static std::vector<Watch> watches() {
  std::vector<Watch> w = {
      // LG G7, 2026-12-09, an NTSC camera, 768 transfers posted: pauses of its USB host, the chip skipping 4 to 15
      // banks at each, every few seconds, from the first second on (logs/rev40/bench/out/g7-an-*.err)
      {"LG G7       g7-an-base-1", {{3410, 6}, {5148, 5}, {7500, 9}, {11398, 13}}, 11488, 11488, true},
      {"LG G7       g7-an-base-2", {{8057, 9}, {12503, 6}, {14356, 16}}, 14490, 14490, true},
      {"LG G7       g7-an-opt-1",
       {{860, 11}, {1475, 10}, {5571, 8}, {8848, 13}, {12434, 1}, {14574, 3}, {37214, 12}}, 37287, 37287, true},
      {"LG G7       g7-an-opt-2", {{770, 15}, {961, 10}, {3127, 10}, {6198, 13}, {18692, 14}}, 18701, 18701, true},
      {"LG G7       g7-an-optoff-1", {{3524, 11}, {4548, 11}, {5671, 4}, {30657, 11}}, 30699, 30699, true},
      // Pixel 8 Pro, cool, the same evening and settings: nothing lost for 20 to 64 s, then one spell of short
      // and skipped banks, 0.01 to 0.3 s long (px-usb-a-*.err; pt1's and rf40's follow a wedge's new start)
      {"Pixel 8 Pro px-usb-a-c40n1", {{63605, 7}, {63860, 16}}, 63950, 63950, false},
      {"Pixel 8 Pro px-usb-a-t40-1", {{64145, 13}}, 64193, 64193, false},
      {"Pixel 8 Pro px-usb-a-pt1", {{20850, 29}}, 20915, 20915, false},
      {"Pixel 8 Pro px-usb-a-rf40", {{36422, 9}, {36560, 6}}, 36590, 36590, false},
      // ... and one spell of 137 blocks in 30 ms, the stream thread on a middle core (k40f2's second open)
      {"Pixel 8 Pro px-usb-a-k40f2 (2)", {{21690, 137}}, 21756, 21756, true},
      // Pixel 8 Pro, 2026-12-02, 256 transfers posted (logs/p8div/off/div-6.log): four blocks as the stream began,
      // one 13.5 s in, and a spell of 18 a second later
      {"Pixel 8 Pro div-6 (256)", {{140, 4}, {13521, 1}, {14632, 18}}, 14714, 14714, false},
      // LG G7 in the field, 2026-12-20 and 22: every fallback in those logs, each on one pause of the USB host
      // (fpvdroid.log's lines; the first: "part 1 late ... 11723 us after due" and 60 blocks skipped)
      {"LG G7       field 12-20, 1", {{213500, 61}}, 213586, 213586, false},
      {"LG G7       field 12-20, 2", {{14800, 19}}, 14898, 14898, false},
      {"LG G7       field 12-20, 3", {{156600, 44}}, 156650, 156650, false},
      {"LG G7       field 12-20, 4", {{11900, 23}}, 11968, 11968, false},
      {"LG G7       field 12-22, 1", {{38200, 14}}, 38304, 38304, false},
      {"LG G7       field 12-22, 2", {{17700, 21}}, 17747, 17747, false},
      {"LG G7       field 12-22, 3", {{24100, 44}}, 24182, 24182, false},
  };
  // Pixel 8 Pro, k40f2's third open: the stream fell apart 7.5 s in and lost 18,879 blocks in 10 s. That watch
  // could not fall back (the falling back had been given up in that run of the app), so its log goes on.
  Watch apart = {"Pixel 8 Pro px-usb-a-k40f2 (3)", {}, -1, 17500, true};
  for (int64_t t = 7600; t <= 17400; t += 200) apart.lost.push_back({t, 378});
  w.push_back(apart);
  return w;
}

static void the_phones_watches() {
  const auto at = [](int64_t ms, const char *never) {
    char b[24];
    if (ms < 0) return std::string(never);
    std::snprintf(b, sizeof b, "%.1f s", ms / 1000.0);
    return std::string(b);
  };
  std::printf("%-32s %-14s %s\n", "watch (fell back at)", "the app's log", "now");
  for (const Watch &w : watches()) {
    const int64_t at_ms = falls(w.lost, w.end_ms);
    std::printf("%-32s %-14s %s\n", w.name, at(w.fell_ms, "could not").c_str(), at(at_ms, "lets it pass").c_str());
    CHECK((at_ms >= 0) == w.kept_up);
    if (w.kept_up && w.fell_ms >= 0) CHECK(at_ms >= w.fell_ms - 250 && at_ms <= w.fell_ms + 250);
  }
}

// ------------------------------------------------------------------------- the rule, case by case

static const int64_t kG = FP::kGraceMs;

static void one_spell_is_let_pass() {
  // at one go, whatever its size short of kHeavy; and over a few polls
  for (const unsigned n : {10u, 13u, 29u, 40u, 99u}) CHECK(falls({{kG + 20000, n}}, kG + 90000) < 0);
  CHECK(falls({{kG + 20000, 6}, {kG + 20200, 6}, {kG + 20400, 6}, {kG + 20800, 6}}, kG + 90000) < 0);
  // fewer than kDrops in the window is no spell at all
  CHECK(falls({{kG + 20000, 9}, {kG + 25400, 9}, {kG + 30800, 9}}, kG + 90000) < 0);
}

static void a_second_spell_falls_back() {
  for (const int64_t apart : {int64_t{1200}, int64_t{2000}, int64_t{12000}, int64_t{28400}, Rule::kAgainMs})
    CHECK(falls({{kG + 20000, 12}, {kG + 20000 + apart, 12}}, kG + 90000) == kG + 20000 + apart);
  // further apart than kAgainMs each is alone; a third within it of the second is not
  CHECK(falls({{kG + 20000, 12}, {kG + 20200 + Rule::kAgainMs, 12}}, kG + 150000) < 0);
  CHECK(falls({{kG + 20000, 12}, {kG + 20200 + Rule::kAgainMs, 12}, {kG + 75000, 12}}, kG + 150000) == kG + 75000);
  // what is lost within kSpellMs of a spell's being noted is that spell
  CHECK(falls({{kG + 20000, 12}, {kG + 20000 + Rule::kSpellMs, 40}}, kG + 90000) < 0);
}

// The grace does not act on a spell, but it remembers one (an LG G7 has one in its first 10 s every time).
static void the_grace_remembers() {
  CHECK(falls({{3000, 12}, {kG + 5000, 12}}, kG + 90000) == kG + 5000);
  CHECK(falls({{3000, 12}, {6000, 30}, {9000, 12}}, kG + 90000) < 0);  // all of it in the grace
  // what the grace lost does not make up the blocks of a spell that falls back: 6 in it and 6 past it are a
  // spell to remember, no more
  CHECK(falls({{3000, 12}, {kG - 400, 6}, {kG + 400, 6}}, kG + 90000) < 0);
  CHECK(falls({{3000, 12}, {kG - 400, 6}, {kG + 400, 6}, {kG + 3000, 10}}, kG + 90000) == kG + 3000);
}

static void heavy_is_no_spell() {
  CHECK(falls({{kG + 20000, Rule::kHeavy}}, kG + 90000) == kG + 20000);
  CHECK(falls({{kG + 20000, 60}, {kG + 20400, 40}}, kG + 90000) == kG + 20400);
  CHECK(falls({{kG + 20000, 60}, {kG + 25400, 40}}, kG + 90000) == kG + 25400);  // (a second spell)
  CHECK(falls({{kG + 20000, 60}, {kG + 20400, 39}}, kG + 90000) < 0);
  // what the grace lost is not weighed: a thousand in it and nothing after
  CHECK(falls({{kG - 1000, 1000}}, kG + 90000) < 0);
}

// Loss that is kept up falls back soon: a link that loses a block every 0.5 s, 7 a second (kp_sim's
// KP_SIM_DROP_EVERY=700), 50 a second, 2000 a second (a throttled Pixel 8 Pro), from the start of the watch and from a
// minute in.
static void loss_kept_up() {
  for (const int64_t from : {int64_t{0}, kG + 60000}) {
    for (const int a_second : {2, 7, 50, 2000}) {
      Losses l;
      for (int64_t t = from; t < from + 30000; t += 100) {
        // (under 10 a second: a block wherever the second's count of them steps)
        const bool step = (t % 1000) * a_second / 1000 != ((t + 100) % 1000) * a_second / 1000;
        const int n = a_second >= 10 ? a_second / 10 : step;
        if (n) l.push_back({t, static_cast<unsigned>(n)});
      }
      const int64_t at = falls(l, from + 30000), counts_from = from < kG ? kG : from;
      // two spells' worth of blocks and kSpellMs more, at the most
      CHECK(at >= counts_from && at - counts_from <= 2 * Rule::kDrops * 1000 / a_second + Rule::kSpellMs + 3 * FP::kPollMs);
    }
  }
}

// Galaxy Tab S8+, 2026-12-26, a watch and then the USB check on an empty channel: the blocks lost in each 5 s, by the status
// lines (one at a time). With the transmitter on it lost none in the two minutes of the next check. By the rule before, a
// watch would have left 40 MS/s after 17.6 s, as the check says, with no picture yet.
static void lost_without_a_picture() {
  Losses l;
  int64_t t = 0;
  for (const int n : {14, 18, 15, 12, 19, 9, 23, 11, 10, 17, 20, 17, 16, 13, 8}) {
    for (int i = 0; i < n; i++) l.push_back({t + (2 * i + 1) * 5000 / (2 * n), 1});
    t += 5000;
  }
  const auto never = [](int64_t) { return false; };
  const auto from = [](int64_t ms) { return [=](int64_t now) { return now >= ms; }; };
  const int64_t with = falls(l, t);
  CHECK(with > kG && with < 25000 && g_unseen == 0);
  CHECK(falls(l, t + 60000, never) < 0 && g_unseen == 1);  // (one line of the log, not one every 5 s)
  CHECK(falls(l, t + 60000, from(t)) < 0);
  // the picture comes while it goes on: spells count from then on, one let pass and one not
  const int64_t late = falls(l, t, from(40000));
  CHECK(late > 40000 + 2000 && late < 40000 + 15000);
  // ... and what was lost just before it came does not make one up
  CHECK(falls({{kG + 20000, 9}, {kG + 22000, 9}, {kG + 40000, 9}, {kG + 42000, 9}}, kG + 90000, from(kG + 21000)) < 0);
  // a spell with a picture is remembered while there is none
  CHECK(falls({{kG + 20000, 12}, {kG + 30000, 12}, {kG + 45000, 12}}, kG + 90000,
              [](int64_t now) { return now < kG + 25000 || now >= kG + 40000; }) == kG + 45000);
  // a picture that is gone for a moment (a weak signal) is one still
  const auto weak = [](int64_t now) { return now % 1000 == 0; };
  CHECK(falls({{kG + 20100, 12}, {kG + 32500, 12}}, kG + 90000, weak) == kG + 32600);
  // a stream that falls apart shows no picture, and falls back all the same
  CHECK(falls({{kG + 20000, Rule::kHeavy}}, kG + 90000, never) == kG + 20000);
}

// What FallbackPolicy does with the rule besides polling it: a spell of the grace is remembered into the watch,
// each watch begins with nothing noted, and a watch that may not fall back does not, whatever it loses.
static void the_policy_and_its_watches() {
  const int64_t g = FP::kGraceMs;
  const auto lose = [](FP &p, int64_t t0, int64_t t1, uint64_t total) {  // polls of that count; true: it fell back
    for (int64_t t = t0; t <= t1; t += FP::kPollMs)
      if (p.poll_due(t) && p.blocks_lost(t, 40e6, total, 0.0, true)) return true;
    return false;
  };
  // a spell in the grace, then one past it: it falls back
  {
    FP p;
    p.watch_started(0);
    CHECK(!lose(p, 0, 3000, 0) && !lose(p, 3200, g + 4800, 12));
    CHECK(lose(p, g + 5000, g + 6000, 24));
  }
  // the same spell past the grace in the watch after one that had a spell (begun with and without the first
  // one's end): the new watch has none noted, so it is let pass
  for (const bool ended : {true, false}) {
    FP p;
    p.watch_started(0);
    CHECK(!lose(p, 0, 1000, 0) && !lose(p, 1200, g - 200, 30));
    if (ended) p.watch_ended();
    p.watch_started(g);
    CHECK(!lose(p, g, 2 * g + 4800, 30));
    CHECK(!lose(p, 2 * g + 5000, 2 * g + 6000, 42));
  }
  // a watch that may not fall back (HDZero's) does not, whatever it loses; the watch after it begins with nothing
  // noted
  {
    FP p;
    p.watch_started(0, false);
    CHECK(!lose(p, 0, 3000, 0) && !lose(p, 3200, g + 60000, 500) && !p.active());
    p.watch_started(g + 60000);
    CHECK(!lose(p, g + 60000, 2 * g + 64800, 500));
    CHECK(!lose(p, 2 * g + 65000, 2 * g + 66000, 512) && lose(p, 2 * g + 70000, 2 * g + 71000, 524));
  }
}

int main() {
  if (!std::getenv("KP_FALLBACK_TESTS_LOG") && !std::freopen("/dev/null", "w", stderr)) return 2;
  set_log_sink([](LogLevel, const char *line) { g_logged = line; });
  the_phones_watches();
  the_policy_and_its_watches();
  one_spell_is_let_pass();
  a_second_spell_falls_back();
  the_grace_remembers();
  heavy_is_no_spell();
  loss_kept_up();
  lost_without_a_picture();
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
