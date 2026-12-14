// Independent two-path IQ replay through separate FrontEnds and the FUS-008 runtime.
// The paths carry the same transmitter picture but have distinct RF delay/noise/fade and
// independent receiver-local timestamp rates. This is a deterministic synthetic test, not
// a claim about physical RTL8812BU path skew.
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <random>
#include <vector>

#include "decoder_tests.h"
#include "fusion_line_runtime.h"

namespace {
using kp::cf;

bool check(bool value, const char *message) {
  if (!value) std::fprintf(stderr, "FAIL: %s\n", message);
  return value;
}

struct Path {
  double delay_samples = 0;
  double timestamp_drift = 0;
  double callback_delay_s = 0;
  double noise_sd = 0.1;
  uint64_t seed = 1;
  double phase = 0;
  double host_now = 200.0;
  std::mt19937 rng{1};
  std::normal_distribution<float> noise{0.0f, 1.0f};

  Path(double delay, double drift, double callback_delay, double noise_level, uint32_t random_seed)
      : delay_samples(delay), timestamp_drift(drift), callback_delay_s(callback_delay),
        noise_sd(noise_level), seed(random_seed), rng(random_seed) {}
};

std::vector<cf> make_iq_block(const Signal &signal, size_t first, size_t count, Path &path) {
  std::vector<cf> iq(count);
  constexpr double tuned_mhz = 5.0;
  constexpr double step = 2.0 * M_PI * 1e6 / kFs;
  for (size_t n = 0; n < count; ++n) {
    const double source = static_cast<double>(first + n) - path.delay_samples;
    const size_t lo = static_cast<size_t>(std::max(0.0, std::floor(source)));
    const size_t hi = std::min(lo + 1, signal.d.size() - 1);
    const double fraction = std::clamp(source - std::floor(source), 0.0, 1.0);
    const double video = signal.d[lo] + (signal.d[hi] - signal.d[lo]) * fraction;
    const double t = static_cast<double>(first + n) / kFs;
    const double fade = 0.78 + 0.22 * std::sin(2.0 * M_PI * 2.3 * t + path.seed * 0.01);
    const double amplitude = 1000.0 * fade;
    path.phase = std::remainder(path.phase + step * (tuned_mhz + video), 2.0 * M_PI);
    const float re = static_cast<float>(amplitude * std::cos(path.phase) + path.noise_sd * path.noise(path.rng));
    const float im = static_cast<float>(amplitude * std::sin(path.phase) + path.noise_sd * path.noise(path.rng));
    iq[n] = cf(re, im);
  }
  return iq;
}

bool replay_standard(const Tv &tv) {
  const Signal signal = video(0.40, on_the_grid, [&](Signal &s, int64_t line, double start) {
    uint32_t state = static_cast<uint32_t>(line + 1) * 0x9e3779b9u;
    for (double us = tv.pic0; us < tv.pic1; us += 0.1) {
      state ^= state << 13; state ^= state >> 17; state ^= state << 5;
      const float level = 0.25f + static_cast<float>((state >> 24) & 0xffu) * (1.2f / 255.0f);
      s.put(start + us * kUs, start + (us + 0.1) * kUs, level);
    }
  }, tv);
  kp::fusion::FusionRuntimeConfig config{};
  config.quality.require_colour = false;
  kp::fusion::FusionLineRuntime runtime({}, config);
  std::array<uint32_t, kp::kFusionLineMaxWidth> output{};
  size_t lines_a = 0, lines_b = 0, outputs = 0;
  bool dropped_b_row = false;
  bool clock_locked_for_drop = false;
  bool fused_after_drop_in_same_field = false;
  uint64_t same_field_fused_rows = 0;
  int64_t max_fused_row_in_dropped_field = -1;
  uint64_t first_fused_field_sequence = UINT64_MAX;
  uint64_t last_fused_field_sequence = UINT64_MAX;
  int64_t dropped_b_picture_row = -1;
  int dropped_b_field_parity = -1;
  uint64_t dropped_b_field_sequence = 0;
  bool queue_rejected = false;
  constexpr size_t block_size = 512;
  Path path_a(0.0, -35e-6, 0.0, 12.0, 11);
  Path path_b(3.25, 145e-6, 0.00012, 24.0, 29);

  const auto make_frontend = [&](Path &path, unsigned decoder_generation, size_t &line_count, bool lane_a) {
    Path *const path_ptr = &path;
    size_t *const line_count_ptr = &line_count;
    return std::make_unique<FrontEnd>(
        kFs, 5e6, [](const Frame &) {}, DecoderOpts{}, PictureOpts{},
        [path_ptr, line_count_ptr, &dropped_b_row, &dropped_b_picture_row,
         &dropped_b_field_parity, &dropped_b_field_sequence, &queue_rejected,
         &clock_locked_for_drop, &runtime, lane_a](const CompletedLine &line) {
          ++(*line_count_ptr);
          // Do not spend the recovery window while the runtime is still acquiring its
          // minimum-span clock fit. Drop a row only after fusion is already clock-locked.
          if (!lane_a && !dropped_b_row && clock_locked_for_drop && line.picture_row >= 50) {
            dropped_b_row = true;
            dropped_b_picture_row = line.picture_row;
            dropped_b_field_parity = line.field_parity;
            dropped_b_field_sequence = line.field_sequence;
            return;
          }
          const double jitter = (static_cast<int>(line.picture_row % 5) - 2) * 0.00002;
          const double host_arrival = path_ptr->host_now + path_ptr->callback_delay_s + jitter;
          const bool accepted = lane_a ? runtime.push_a(line, host_arrival)
                                       : runtime.push_b(line, host_arrival);
          if (!accepted) {
            queue_rejected = true;
            static bool logged_a = false, logged_b = false;
            bool &logged = lane_a ? logged_a : logged_b;
            if (!logged) {
              logged = true;
              std::fprintf(stderr,
                  "queue rejected %s row: id=%d parity=%d row=%lld src=%.9f completion=%.9f "
                  "width=%d valid=%d pixels=%d samples=%d src_valid=%d completion_valid=%d\n",
                  lane_a ? "A" : "B", line.identity_valid, line.field_parity,
                  static_cast<long long>(line.picture_row), line.source_line_time_estimate,
                  line.row_completion_time_estimate, line.width, line.identity_valid, line.pixels != nullptr,
                  line.samples_valid, line.source_line_time_valid, line.row_completion_time_valid);
            }
          }
        },
        LineSinkIdentity{1, decoder_generation, true});
  };

  auto fe_a = make_frontend(path_a, 101, lines_a, true);
  auto fe_b = make_frontend(path_b, 202, lines_b, false);

  for (size_t at = 0; at < signal.d.size(); at += block_size) {
    const size_t count = std::min(block_size, signal.d.size() - at);
    auto iq_a = make_iq_block(signal, at, count, path_a);
    auto iq_b = make_iq_block(signal, at, count, path_b);
    std::vector<float> demod_a, demod_b;
    fe_a->demod(iq_a.data(), iq_a.size(), demod_a);
    fe_b->demod(iq_b.data(), iq_b.size(), demod_b);

    const double source_a = 200.0 + (static_cast<double>(at + count - 1) / kFs) *
                                       (1.0 + path_a.timestamp_drift);
    const double source_b = 200.003 + (static_cast<double>(at + count - 1) / kFs) *
                                       (1.0 + path_b.timestamp_drift);
    const double host_now = 200.0 + static_cast<double>(at + count - 1) / kFs;
    path_a.host_now = host_now;
    path_b.host_now = host_now;
    fe_a->decode(demod_a, source_a);
    fe_b->decode(demod_b, source_b);

    const double process_now = host_now + 0.003;
    for (int drain = 0; drain < 16; ++drain) {
      const auto result = runtime.process(process_now, output);
      if (result.output == kp::fusion::FusionRuntimeOutput::None) break;
      ++outputs;
      if (result.output == kp::fusion::FusionRuntimeOutput::Fused) {
        if (first_fused_field_sequence == UINT64_MAX) first_fused_field_sequence = result.field_sequence;
        last_fused_field_sequence = result.field_sequence;
        if (dropped_b_row && result.field_parity == dropped_b_field_parity &&
            result.field_sequence == dropped_b_field_sequence) {
          ++same_field_fused_rows;
          max_fused_row_in_dropped_field = std::max(max_fused_row_in_dropped_field, result.picture_row);
          if (result.picture_row > dropped_b_picture_row) fused_after_drop_in_same_field = true;
        }
      }
      if (result.width != 720 || result.picture_row < 0 ||
          result.field_parity < 0 || result.field_parity > 1) {
        std::fprintf(stderr, "invalid %s output row metadata\n", tv.std.name);
        return false;
      }
    }
    clock_locked_for_drop = runtime.clock_lock_status(process_now).state == kp::FusionClockLockState::Locked;
  }

  const double host_end = 200.0 + static_cast<double>(signal.d.size() - 1) / kFs + 0.003;
  const auto status = runtime.clock_lock_status(host_end);
  const auto &diag = runtime.diagnostics();
  if (!fused_after_drop_in_same_field) {
    std::fprintf(stderr, "%s dropped B identity: field=%llu parity=%d row=%lld; same-field fused=%llu max-row=%lld; fused field-sequence range=%llu..%llu\n",
                 tv.std.name, static_cast<unsigned long long>(dropped_b_field_sequence),
                 dropped_b_field_parity, static_cast<long long>(dropped_b_picture_row),
                 static_cast<unsigned long long>(same_field_fused_rows),
                 static_cast<long long>(max_fused_row_in_dropped_field),
                 static_cast<unsigned long long>(first_fused_field_sequence),
                 static_cast<unsigned long long>(last_fused_field_sequence));
  }
  std::fprintf(stderr, "queue rejection causes: A payload=%llu source-regress=%llu completion-regress=%llu; B payload=%llu source-regress=%llu completion-regress=%llu\n",
      static_cast<unsigned long long>(runtime.invalid_payload_a()), static_cast<unsigned long long>(runtime.source_time_regressions_a()), static_cast<unsigned long long>(runtime.completion_time_regressions_a()),
      static_cast<unsigned long long>(runtime.invalid_payload_b()), static_cast<unsigned long long>(runtime.source_time_regressions_b()), static_cast<unsigned long long>(runtime.completion_time_regressions_b()));

  const bool ok = check(fe_a->stats().acquisitions > 0 && fe_a->stats().losses == 0,
                        "A decoder locks without losses") &&
                   check(fe_b->stats().acquisitions > 0 && fe_b->stats().losses == 0,
                        "B decoder locks without losses") &&
                   check(lines_a > 100 && lines_b > 100, "both paths produce completed rows") &&
                   check(dropped_b_row, "one B callback is dropped") &&
                   check(!queue_rejected, "all completed rows offered to the runtime are accepted") &&
                   check(status.state == kp::FusionClockLockState::Locked,
                        "independent receiver timestamp clocks acquire relative lock") &&
                   check(diag.fused_rows > 0 && outputs > 0,
                        "runtime emits fused rows during independent IQ replay") &&
                   check(fused_after_drop_in_same_field,
                        "runtime resumes fused output on a later B row in the same field") &&
                   check(runtime.queue_depth_a() <= kp::fusion::FusionLineRuntime::kQueueCapacity &&
                         runtime.queue_depth_b() <= kp::fusion::FusionLineRuntime::kQueueCapacity,
                        "both completed-row queues remain bounded");

  if (ok) {
    std::printf("%s dual-IQ replay: A=%zu rows B=%zu rows fused=%llu drift=%.1f ppm max-skew=%.3f ms\n",
                tv.std.name, lines_a, lines_b,
                static_cast<unsigned long long>(diag.fused_rows), diag.last_clock_drift_ppm,
                diag.maximum_absolute_pair_skew_s * 1000.0);
  }
  return ok;
}
}  // namespace

int main() {
  const bool ntsc = replay_standard(kNtscTv);
  const bool pal = replay_standard(kPalTv);
  if (!ntsc || !pal) return 1;
  std::puts("Independent dual-IQ fusion replay passed");
  return 0;
}
