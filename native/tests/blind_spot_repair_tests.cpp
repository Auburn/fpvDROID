// kp_blind_spot_repair_tests: where and when the radio has the adapter's DC filter undone (radio/blind_spot_repair.h), on a
// stream the test makes as the chip does (ctest: "blind_spot_repair"; the undoing itself: dc_restore_tests.cpp). Plain
// checks, as in radio_tests.cpp.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "bank_holes.h"
#include "blind_spot_repair.h"
#include "cases.h"
#include "log.h"

using namespace kp;
using At = BlindSpotRepair::At;
using Stream = BlindSpotRepair::Stream;

static int g_checks = 0, g_failed = 0;
#define CHECK(c)                                                                  \
  do {                                                                            \
    g_checks++;                                                                   \
    if (!(c)) {                                                                   \
      g_failed++;                                                                 \
      std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c);  \
    }                                                                             \
  } while (0)

// A strong FM video carrier as the chip gives it, bank after bank: lines whose sync tip sits 0.2 MHz from the
// stream's centre and whose picture sits 2.6 MHz from it, with a running mean of 5.6 us taken off (the chip's DC
// filter). limit > 0: I and Q each cut off there (a signal too strong for the chip).
struct ChipStream {
  double fs;
  float limit = 0;
  double ph = 0.3;
  cf mean{};
  size_t at = 0;
  std::vector<cf> bank() {
    std::vector<cf> y(BankHoles::kBank);
    const float g = static_cast<float>(1 / (5.6e-6 * fs));
    const size_t line = static_cast<size_t>(63.55e-6 * fs), tip = static_cast<size_t>(4.7e-6 * fs);
    for (cf &v : y) {
      ph = std::remainder(ph + 2 * M_PI * (at++ % line < tip ? 0.2e6 : 2.6e6) / fs, 2 * M_PI);
      const cf x(static_cast<float>(1000 * std::cos(ph)), static_cast<float>(1000 * std::sin(ph)));
      mean += g * (x - mean);
      v = x - mean;
      if (limit > 0) v = cf(std::clamp(v.real(), -limit, limit), std::clamp(v.imag(), -limit, limit));
    }
    return y;
  }
};

// `banks` of the chip's stream through the repair, the same samples as path A and (with_b) as path B, a bank
// every `ms` of the clock from t on. How many of them came out changed, on each path.
struct Changed {
  int a = 0, b = 0;
};
static Changed repair(BlindSpotRepair &r, ChipStream &chip, const Stream &s, int banks, bool with_b = false,
                      int64_t *t = nullptr, int64_t ms = 0) {
  Changed n;
  for (int i = 0; i < banks; i++) {
    const std::vector<cf> y = chip.bank();
    std::vector<cf> a = y, b = y;
    if (r.next(s, t ? *t : 0) != At::None) r.run(a, with_b ? &b : nullptr, {});
    if (t) *t += ms;
    n.a += a != y;
    n.b += b != y;
  }
  return n;
}

static constexpr Stream kOnChannel{.fs = 20e6, .shift_hz = 0, .combined = false, .at_ceiling = false};
// (a stage is sure of a stream's own offset after some 9 banks, and puts nothing back before)
static constexpr int kRepairBanks = 20;

// Where a bank is repaired: by the stream it is of, and by how its antennas are used.
static void repair_where_the_blind_spot_is_in_the_picture() {
  struct Case {
    Stream s;
    At at;
  };
  for (const Case &c : {
           Case{{40e6, 0, true, false}, At::Sum},  // the DC point near the carrier: two antennas combined, on their sum
           Case{{40e6, 2.5e6, true, false}, At::Sum},
           Case{{20e6, -2.5e6, true, false}, At::Sum},
           Case{{40e6, 0, true, true}, At::Paths},  // ... but at the receiver's ceiling
           Case{{40e6, -2.5e6, false, false}, At::Paths},  // Best, or antenna A alone
           Case{{20e6, 0, false, true}, At::Paths},
           Case{{40e6, 6e6, true, false}, At::None},  // tuned beside the channel
           Case{{40e6, -6e6, false, false}, At::None},
           Case{{5e6, 1.9e6, true, false}, At::None},  // a USB 2 link's folded stream
           Case{{5e6, 0, false, false}, At::None},
       })
    CHECK(BlindSpotRepair().next(c.s, 0) == c.at);
}

// ... unless the setting or the debug switch says not; either is taken up by the next bank.
static void repair_by_the_setting() {
  BlindSpotRepair r;
  ChipStream chip{20e6};
  r.set_wanted(false);
  CHECK(repair(r, chip, kOnChannel, kRepairBanks).a == 0);
  r.set_wanted(true);  // no retune: the next banks have it
  CHECK(repair(r, chip, kOnChannel, kRepairBanks).a > 0);
  r.set_allowed(false);  // KP_DC=0, whatever the setting says
  CHECK(repair(r, chip, kOnChannel, kRepairBanks).a == 0);
  r.set_allowed(true);
  r.set_wanted(false);
  CHECK(repair(r, chip, kOnChannel, kRepairBanks).a == 0);
}

// Path B's samples go through a stage of their own, when they are given: an antenna that joins later starts its
// own way in, and path A's goes on.
static void repair_each_path_by_its_own_stage() {
  BlindSpotRepair r;
  ChipStream chip{20e6};
  const Changed alone = repair(r, chip, kOnChannel, kRepairBanks);
  CHECK(alone.a > 0 && alone.b == 0);
  const Changed first = repair(r, chip, kOnChannel, 1, true);
  CHECK(first.a == 1 && first.b == 0);  // B's stage has only now seen its first bank
  const Changed both = repair(r, chip, kOnChannel, kRepairBanks, true);
  CHECK(both.a == kRepairBanks && both.b > 0);
}

// Two antennas combined are repaired each by itself from when the stream is at the receiver's ceiling, and on their sum
// again once it has not been for kCeilingMs, or another stream begins. A change between the two ways starts the stages
// afresh: a stream that comes and goes about the ceiling has a single one.
static void repair_each_antenna_near_the_ceiling() {
  BlindSpotRepair r;
  constexpr int64_t kNear = BlindSpotRepair::kCeilingMs;
  const auto at = [&](bool ceiling, int64_t t) { return r.next({20e6, 0, true, ceiling}, t); };
  CHECK(at(false, 0) == At::Sum && at(false, 50) == At::Sum && at(true, 100) == At::Paths && at(false, 150) == At::Paths);
  bool paths = true;
  for (int64_t t = 200; t <= 5 * kNear; t += 50) paths = paths && at(t / 250 % 2 != 0 || t == 5 * kNear, t) == At::Paths;
  CHECK(paths);
  CHECK(at(false, 6 * kNear - 1) == At::Paths && at(false, 6 * kNear) == At::Sum && at(true, 7 * kNear) == At::Paths);
  r.new_stream();
  CHECK(at(false, 7 * kNear + 50) == At::Sum);
}

// The sum of two antennas (here path B is A, smaller and turned) is repaired as a path is. After it each path's stage
// starts afresh.
static void repair_two_antennas_on_their_sum() {
  BlindSpotRepair r, path;
  constexpr Stream kCombined{.fs = 20e6, .shift_hz = 0, .combined = true, .at_ceiling = false};
  ChipStream chip{20e6};
  const cf c = cf(0.7f, 0) + cf(0.1f, 0.3f) * cf(0.36f, -0.48f);  // (a weight for A, and one for B times what B is of A)
  double worst = 0;
  int changed = 0;
  for (int k = 0; k < 2 * kRepairBanks; k++) {
    std::vector<cf> a = chip.bank(), sum;
    for (const cf v : a) sum.push_back(c * v);
    const std::vector<cf> before = sum;
    CHECK(r.next(kCombined, 0) == At::Sum && path.next(kOnChannel, 0) == At::Paths);
    r.run(sum, nullptr, {});
    path.run(a, nullptr, {});
    changed += sum != before;
    for (size_t i = 0; i < a.size(); i++) worst = std::max(worst, static_cast<double>(std::abs(sum[i] - c * a[i])));
  }
  CHECK(changed > 0 && worst < 1);
  CHECK(repair(r, chip, kOnChannel, 1, true).a == 0);
  CHECK(repair(r, chip, kOnChannel, kRepairBanks, true).b > 0);
}

// What stands in a bank's holes is left as it is, and does not disturb the stages: the samples that came are repaired as in
// a stream without holes, 40 us after one to 5 counts in 1000 (1.4 as measured; 67 with the noise taken for samples).
static void repair_leaves_a_banks_holes_out() {
  BlindSpotRepair whole, holed;
  ChipStream chip{20e6};
  uint32_t seed = 1;
  bool alone = true;
  double worst = 0;
  for (int k = 0; k < 4 * kRepairBanks; k++) {
    std::vector<cf> a = chip.bank(), b = a;
    const BankHoles holes = k >= 2 * kRepairBanks && k % 2 == 0 ? BankHoles::pattern(static_cast<size_t>(k / 2)) : BankHoles{};
    if (holes) noise_in_holes(b.data(), holes, seed);
    const std::vector<cf> before = b;
    whole.next(kOnChannel, 0), holed.next(kOnChannel, 0);
    whole.run(a, nullptr, {});
    holed.run(b, nullptr, holes);
    holes.runs(b.size(), [&](size_t from, size_t to, bool hole) {
      for (size_t i = from; i < to; i++) {
        if (hole) alone = alone && b[i] == before[i];
        else if (i >= from + 800) worst = std::max(worst, static_cast<double>(std::abs(a[i] - b[i])));
      }
    });
  }
  CHECK(alone);
  CHECK(worst < 5);
  if (std::getenv("KP_TEST_VERBOSE")) std::printf("beside the holes: %.2f counts off at worst\n", worst);
}

// A new stream (another carrier or rate, a watch started again) has the stages start afresh: nothing is put back
// until they know it.
static void repair_starts_afresh_with_a_new_stream() {
  BlindSpotRepair r;
  ChipStream chip{20e6};
  CHECK(repair(r, chip, kOnChannel, kRepairBanks).a > 0);
  CHECK(repair(r, chip, kOnChannel, 1).a == 1);  // at work on every bank by now
  r.new_stream();
  CHECK(repair(r, chip, kOnChannel, 1).a == 0);
  CHECK(repair(r, chip, kOnChannel, kRepairBanks).a > 0);
}

// What the log says, every kLookMs of the caller's clock while at work: that the filter is undone, or left as it
// is, at each change (and again for a new stream); a signal too strong for the adapter once more than half of the
// samples since the last look were clipped, and no longer once under a tenth were.
static std::vector<std::string> g_repair_log;
static int repair_said(const char *what) {
  int n = 0;
  for (const std::string &line : g_repair_log) n += line.find(what) != std::string::npos;
  return n;
}
static void repair_says_what_it_finds() {
  g_repair_log.clear();
  set_log_sink([](LogLevel, const char *line) { g_repair_log.push_back(line); });
  BlindSpotRepair r;
  ChipStream chip{20e6};
  int64_t t = 1000;
  const int64_t ms = BlindSpotRepair::kLookMs / 10;  // a look every 10 banks
  repair(r, chip, kOnChannel, 30, false, &t, ms);
  CHECK(repair_said("DC filter undone") == 1 && repair_said("left as it is") == 0);
  CHECK(repair_said("too strong") == 0);
  chip.limit = 930;  // the carrier is 1000: clipped
  repair(r, chip, kOnChannel, 30, false, &t, ms);
  CHECK(repair_said("signal too strong for the adapter") == 1);
  repair(r, chip, kOnChannel, 30, false, &t, ms);  // it stays so: said once
  CHECK(repair_said("too strong") == 1);
  chip.limit = 0;
  repair(r, chip, kOnChannel, 100, false, &t, ms);
  CHECK(repair_said("signal no longer too strong for the adapter") == 1 && repair_said("too strong") == 2);
  r.new_stream();
  repair(r, chip, kOnChannel, 1, false, &t, ms);
  CHECK(repair_said("DC filter undone") == 2);
  r.set_wanted(false);
  repair(r, chip, kOnChannel, 2, false, &t, ms);
  CHECK(repair_said("left as it is") == 1);
  set_log_sink(nullptr);
}

int main(int argc, char **argv) {
  static const TestCase cases[] = {
      KP_CASE(repair_where_the_blind_spot_is_in_the_picture),
      KP_CASE(repair_by_the_setting),
      KP_CASE(repair_each_path_by_its_own_stage),
      KP_CASE(repair_each_antenna_near_the_ceiling),
      KP_CASE(repair_two_antennas_on_their_sum),
      KP_CASE(repair_leaves_a_banks_holes_out),
      KP_CASE(repair_starts_afresh_with_a_new_stream),
      KP_CASE(repair_says_what_it_finds),
  };
  run_cases(cases, argc, argv);
  std::fprintf(stderr, "kp_blind_spot_repair_tests: %d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
