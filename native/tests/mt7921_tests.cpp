// kp_mt7921_tests: the MT7921AU as the radio's adapter (radio/mt7921_adapter.h), on a driver of the test's own: this file
// has every birriasdr_ function the adapter calls (ctest: "mt7921.<case>"). What its banks hold, what they say they are
// of after a retune, a change of gain or of rate, and what a gap or a stream that ends comes to.
#include "mt7921_adapter.h"

#include <birriasdr.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#include "bank_paths.h"
#include "cases.h"
#include "mute_repair.h"
#include "stream88xx.h"

using namespace kp;
using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

static int g_checks = 0, g_failed = 0;
#define CHECK(c)                                                        \
  do {                                                                  \
    g_checks++;                                                         \
    if (!(c)) {                                                         \
      g_failed++;                                                       \
      std::printf("%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); \
    }                                                                   \
  } while (0)

// ------------------------------------------------------------------------- the driver
struct birriasdr_dev {
  std::atomic<uint32_t> rate{0};
  std::atomic<uint64_t> hz{0};
  std::atomic<int> lna{-1};
  std::atomic<bool> reading{false}, cancel{false};
  birriasdr_recovery_cb_t gap_cb = nullptr;
  void *gap_context = nullptr;
};
namespace {
birriasdr_dev g_dev;
std::atomic<int> g_open_error{0};
std::atomic<int> g_end_with{0};     // the read ends with this error
std::atomic<int> g_gap_ms{0};       // the next block comes this much later, after a gap
std::atomic<int> g_late_us;  // how late the block after the gap came: a busy computer's doing, and it counts as gap
std::atomic<int> g_starts{0};       // reads begun
std::atomic<int> g_busy{0};         // so many setters to refuse
bool refuse() { return g_dev.reading && g_busy > 0 && g_busy-- > 0; }
}  // namespace

extern "C" {
int birriasdr_get_device_info(uint32_t index, birriasdr_device_info *info) {
  if (index) return BIRRIASDR_ERROR_NO_DEVICE;
  *info = {};
  info->capabilities = BIRRIASDR_CAP_RX;
  return 0;
}
int birriasdr_open(birriasdr_dev_t **d, uint32_t) {
  if (g_open_error) return g_open_error;
  *d = &g_dev;
  return 0;
}
int birriasdr_open_fd(birriasdr_dev_t **d, int) { return birriasdr_open(d, 0); }
int birriasdr_close(birriasdr_dev_t *d) { return d->reading ? BIRRIASDR_ERROR_BUSY : 0; }
const char *birriasdr_strerror(int) { return "the test's"; }
int birriasdr_set_sample_rate(birriasdr_dev_t *d, uint32_t r) {
  if (d->reading) return BIRRIASDR_ERROR_BUSY;
  d->rate = r;
  return 0;
}
int birriasdr_set_center_freq(birriasdr_dev_t *d, uint64_t hz) {
  if (refuse()) return BIRRIASDR_ERROR_BUSY;
  d->hz = hz;
  return 0;
}
int birriasdr_set_tuner_gain_mode(birriasdr_dev_t *, int) { return 0; }
int birriasdr_set_gain_codes(birriasdr_dev_t *d, const birriasdr_gain *g) {
  if (refuse()) return BIRRIASDR_ERROR_BUSY;
  d->lna = g->lna;
  return 0;
}
int birriasdr_set_recovery(birriasdr_dev_t *d, uint32_t, birriasdr_recovery_cb_t cb, void *context) {
  d->gap_cb = cb, d->gap_context = context;
  return 0;
}
int birriasdr_cancel_async(birriasdr_dev_t *d) {
  if (!d->reading) return BIRRIASDR_ERROR_STATE;
  d->cancel = true;
  return 0;
}
// Every sample says what the chip had when it was taken: I the frequency in 5 MHz steps, Q the amplifier's step. In
// blocks that are no whole banks.
int birriasdr_read_async(birriasdr_dev_t *d, birriasdr_read_async_cb_t cb, void *context, uint32_t, uint32_t) {
  d->cancel = false;
  d->reading = true;
  g_starts++;
  constexpr uint32_t n = 6144;
  std::vector<int16_t> iq(2 * n);
  uint64_t sent = 0;
  auto due = Clock::now();
  int rc = 0;
  while (!d->cancel && !(rc = g_end_with)) {
    const int ms = g_gap_ms.exchange(0);
    if (ms) {
      birriasdr_recovery_event e{};
      e.error = BIRRIASDR_ERROR_OVERRUN;
      d->gap_cb(&e, d->gap_context);
      due += milliseconds(ms);
    }
    due += std::chrono::nanoseconds(static_cast<int64_t>(n * 1e9 / d->rate));
    std::this_thread::sleep_until(due);
    for (uint32_t i = 0; i < n; i++)
      iq[2 * i] = static_cast<int16_t>(4 * (d->hz / 5000000)), iq[2 * i + 1] = static_cast<int16_t>(-4 * d->lna);
    if (ms) g_late_us = static_cast<int>((Clock::now() - due) / std::chrono::microseconds(1));
    cb(iq.data(), n, sent, context);
    sent += n;
  }
  d->reading = false;
  return rc;
}
}

// ------------------------------------------------------------------------- the adapter on it
namespace {
struct Got {
  wsdr::BankMeta m;
  int i, q;    // the first sample
  bool alike;  // and the others the same
};
struct Rig {
  std::mutex m;
  std::vector<Got> got;
  std::unique_ptr<Adapter> a = find_mt7921(-1);
  wsdr::RxSettings s;
  Rig() {
    g_open_error = g_end_with = g_gap_ms = g_starts = g_busy = 0;
    s.freq = 5769e6;
    s.rate_sel = 1;
    s.gain_db = 30;
    a->open(s, -1, {}, -1);
    a->start([this](const uint8_t *b, size_t n, const wsdr::BankMeta &meta) {
      std::vector<std::complex<float>> x(n / 8);
      unpack_path(0, b, x.size(), x.data());
      bool alike = n == 8 * wsdr::Stream8822b::kBankSamples;
      for (const auto &v : x) alike &= v == x[0];
      std::lock_guard<std::mutex> l(m);
      got.push_back({meta, static_cast<int>(x[0].real()), static_cast<int>(x[0].imag()), alike});
    });
  }
  std::vector<Got> take() {
    std::lock_guard<std::mutex> l(m);
    return std::exchange(got, {});
  }
  std::vector<Got> run(int ms) {
    std::this_thread::sleep_for(milliseconds(ms));
    return take();
  }
};

void banks_say_what_they_hold() {
  Rig r;
  const auto g = r.run(150);
  CHECK(g.size() > 300);
  uint64_t seq = 0;
  bool whole = true, numbered = true, said = true;
  for (const Got &b : g) {
    whole &= b.alike && b.i == 1154 && b.q == -5;  // 5770 MHz; negative values keep their sign
    numbered &= b.m.seq == seq++ && b.m.gap == 0 && b.m.gen == g[0].m.gen;
    said &= b.m.fs == 40e6 && b.m.centre_hz == 5770e6 && b.m.shift_hz == -1e6 && b.m.gain_db == 30;
  }
  CHECK(whole);
  CHECK(numbered);
  CHECK(said);
  const auto st = r.a->status();
  CHECK(st.running && st.state == wsdr::RxState::Streaming && st.restarts == 0 && st.banks >= g.size());
}

// No bank says one frequency and holds another's samples; the retune is a new run, and does not start the chip again.
void a_retune_begins_a_run() {
  Rig r;
  r.run(50);
  uint32_t gen = 0;
  for (const double mhz : {5865., 5658., 5917.}) {
    r.s.freq = mhz * 1e6;
    r.s.centre = r.s.freq + 6e6;
    r.a->set(r.s);
    const auto g = r.run(60);
    const Got &last = g.back();
    CHECK(last.m.centre_hz == std::round(r.s.centre / 5e6) * 5e6);
    CHECK(last.m.centre_hz + last.m.shift_hz == r.s.freq);
    CHECK(last.m.gen != gen);
    gen = last.m.gen;
    bool agree = true;
    for (const Got &b : g) agree &= b.alike && b.i == std::lround(b.m.centre_hz / 5e6);
    CHECK(agree);
  }
  CHECK(g_starts == 1);
  // the same centre: the same run
  r.s.freq += 1e6;
  r.a->set(r.s);
  CHECK(r.run(40).back().m.gen == gen);
}

// The gain goes in while the stream runs on, and a bank is stamped only once it is sure to have been taken at it.
void a_gain_change_keeps_the_run() {
  Rig r;
  const uint32_t gen = r.run(60).back().m.gen;
  for (const auto &[db, lna] : {std::pair{15., 3}, {0., 0}, {30., 5}}) {
    r.s.gain_db = db;
    r.a->set(r.s);
    const auto g = r.run(60);
    CHECK(g.back().m.gain_db == db && g.back().q == -lna && g.back().m.gen == gen);
    bool honest = true, unsure = false;
    for (const Got &b : g) {
      unsure |= b.m.gain_db < 0;
      if (b.m.gain_db == db) honest &= b.alike && b.q == -lna;
    }
    CHECK(honest);
    CHECK(unsure);
  }
}

void a_refused_write_is_tried_again() {
  Rig r;
  r.run(30);
  g_busy = 4;
  r.s.freq = 5865e6;
  r.s.gain_db = 0;
  r.a->set(r.s);
  const Got last = r.run(120).back();
  CHECK(last.i == 1173 && last.m.centre_hz == 5865e6 && last.q == 0 && last.m.gain_db == 0);
}

void another_rate_starts_the_stream_again() {
  Rig r;
  r.run(30);
  r.s.rate_sel = 2;
  r.s.freq = 5800e6;
  r.a->set(r.s);
  const Got last = r.run(120).back();
  CHECK(g_starts == 2 && last.m.fs == 20e6 && last.i == 1160);
  CHECK(r.a->status().restarts == 0);  // (asked for: no fault)
}

// 4 ms gone are some 20 banks, told in the numbers; the run goes on. A quarter of a second is a start from nothing.
void a_gap_is_counted_by_the_clock() {
  Rig r;
  const wsdr::BankMeta before = r.run(60).back().m;
  g_gap_ms = 4;
  auto g = r.run(60);
  uint64_t gap = 0, holes = 0;
  bool whole = true;
  for (size_t i = 0; i < g.size(); i++) {
    gap += g[i].m.gap, whole &= g[i].alike;
    holes += g[i].m.seq - (i ? g[i - 1].m.seq : before.seq) - 1;  // (the gap may be ahead of the first)
  }
  const uint64_t late = g_late_us / 200;  // in banks, of 0.2 ms
  if (gap < 17 || gap > 25 + late)
    std::printf("a gap of %d banks, %d late\n", static_cast<int>(gap), static_cast<int>(late));
  CHECK(gap >= 17 && gap <= 25 + late);
  CHECK(holes == gap && whole && g.back().m.gen == before.gen);
  CHECK(r.a->status().drops == gap && r.a->status().restarts == 0);
  g_gap_ms = 250;
  g = r.run(320);
  CHECK(g.back().m.gen != before.gen && r.a->status().restarts == 1);
}

void a_stream_that_ends() {
  {
    Rig r;
    r.run(30);
    g_end_with = BIRRIASDR_ERROR_IO;  // once
    std::this_thread::sleep_for(milliseconds(20));
    g_end_with = 0;
    CHECK(r.run(200).size() > 50);
    CHECK(r.a->status().running && r.a->status().restarts == 1);
    g_end_with = BIRRIASDR_ERROR_IO;  // for good
    std::this_thread::sleep_for(milliseconds(800));
    CHECK(!r.a->status().running && r.a->status().gave_up == wsdr::RxGaveUp::StreamFailing);
  }
  Rig r;
  r.run(30);
  g_end_with = BIRRIASDR_ERROR_NO_DEVICE;
  std::this_thread::sleep_for(milliseconds(30));
  CHECK(!r.a->status().running && r.a->status().state == wsdr::RxState::Lost);
  CHECK(r.a->status().gave_up == wsdr::RxGaveUp::AdapterLost);
}

// An FM signal with the chip's mutes in it (a sample that stands, 7 or 53 zeros, ringing) comes out near what it was,
// whatever blocks it comes in; one without comes out as it went in, and so does a silence.
void mutes_are_bridged() {
  constexpr size_t n = 60000;
  std::vector<int16_t> clean(2 * n);
  double phase = 0;
  for (size_t i = 0; i < n; i++) {
    phase += 2 * M_PI * (-7 + 3 * std::sin(2 * M_PI * i / 2500.)) / 40;
    clean[2 * i] = static_cast<int16_t>(std::lround(2000 * std::cos(phase)));
    clean[2 * i + 1] = static_cast<int16_t>(std::lround(2000 * std::sin(phase)));
  }
  const auto through = [](const std::vector<int16_t> &in, size_t block, uint64_t *mutes) {
    MuteRepair r;
    std::vector<int16_t> all;
    for (size_t at = 0; at < in.size() / 2; at += block) {
      const int16_t *out;
      const size_t got = r.push(&in[2 * at], std::min(block, in.size() / 2 - at), &out);
      all.insert(all.end(), out, out + 2 * got);
    }
    *mutes = r.mutes();
    return all;
  };
  std::vector<int16_t> hurt = clean;
  uint64_t made = 0;
  for (size_t at = 500; at + 500 < n; at += 997, made++) {
    const size_t zeros = made % 2 ? 7 : 53;
    for (size_t k = 0; k < 5; k++) std::copy_n(&clean[2 * at], 2, &hurt[2 * (at + k)]);
    std::fill_n(&hurt[2 * (at + 5)], 2 * zeros, int16_t{0});
    for (size_t k = 0; k < 3; k++) hurt[2 * (at + 5 + zeros + k)] /= 3;
  }
  uint64_t mutes;
  std::vector<int16_t> first;
  for (const size_t block : {2048, 6144, 101, 1}) {
    const auto out = through(hurt, block, &mutes);
    CHECK(mutes == made);
    CHECK(out.size() / 2 + 200 >= n);
    double worst = 0;
    for (size_t i = 0; i < out.size() / 2; i++)
      worst = std::max(worst, std::hypot(double(out[2 * i] - clean[2 * i]), double(out[2 * i + 1] - clean[2 * i + 1])));
    CHECK(worst < 600);  // 17 degrees of phase
    if (first.empty()) first = out;
    CHECK(std::equal(first.begin(), first.begin() + std::min(first.size(), out.size()), out.begin()));
  }
  const auto same = through(clean, 2048, &mutes);
  CHECK(mutes == 0 && std::equal(same.begin(), same.end(), clean.begin()));
  std::fill_n(&clean[2 * 20000], 2 * 1000, int16_t{0});
  const auto silent = through(clean, 1 << 14, &mutes);
  CHECK(mutes == 0 && std::equal(silent.begin(), silent.end(), clean.begin()));
}

void an_open_that_fails_says_why() {
  Rig r;
  r.a->close();
  g_open_error = BIRRIASDR_ERROR_UNSUPPORTED;
  std::string said;
  try {
    r.a->open(r.s, -1, {}, -1);
  } catch (const std::exception &e) {
    said = e.what();
  }
  CHECK(said.find("USB 3") != std::string::npos);
  setenv("KP_ADAPTER", "realtek", 1);
  CHECK(find_mt7921(-1) == nullptr);
  unsetenv("KP_ADAPTER");
}
}  // namespace

int main(int argc, char **argv) {
  static const TestCase cases[] = {
      KP_CASE(banks_say_what_they_hold),      KP_CASE(a_retune_begins_a_run),
      KP_CASE(a_gain_change_keeps_the_run),   KP_CASE(a_refused_write_is_tried_again),
      KP_CASE(another_rate_starts_the_stream_again), KP_CASE(a_gap_is_counted_by_the_clock),
      KP_CASE(a_stream_that_ends),            KP_CASE(mutes_are_bridged),
      KP_CASE(an_open_that_fails_says_why),
  };
  run_cases(cases, argc, argv);
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
