// The optional completed-line callback: the final row and its decoder-local metadata, with and without comb delay.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <map>
#include <string_view>
#include <utility>
#include <vector>

#include "decoder_tests.h"
#include "line_draw.h"
#include "line_separator.h"

struct SeenLine {
  int field_parity;
  uint64_t field_sequence;
  int64_t picture_row;
  uint64_t decoder_line_index;
  uint64_t stream_epoch;
  double line_grid_sample;
  bool hsync_locked;
  bool holdover;
  bool colour_valid;
  bool pal_v_switched;
  bool samples_valid;
  uint64_t input_generation, decoder_generation, completion_line_index;
  double source_time, completion_time;
  bool source_time_valid, completion_time_valid;
};

static void completed_lines_keep_the_delayed_rows_metadata() {
  for (const Tv *tv : kBothTv) {
    const Signal signal = moving_stripes(0.24, *tv);
    for (const bool comb : {false, true}) {
      PictureOpts picture;
      picture.comb = comb;
      std::vector<SeenLine> lines;
      std::vector<std::vector<uint8_t>> frames;
      FrontEnd fe(kFs, 0, [&](const Frame &f) {
        if (f.finished())
          frames.emplace_back(f.data, f.data + static_cast<size_t>(f.width) * f.height * 4);
      }, DecoderOpts{}, picture, [&](const CompletedLine &line) {
        CHECK(line.pixels != nullptr);
        CHECK(line.width == 720);
        CHECK(line.pal == (tv == &kPalTv));
        CHECK(line.field_parity == 0 || line.field_parity == 1);
        CHECK(line.picture_row >= 0 && line.picture_row < tv->std.window.lines);
        CHECK(line.line_grid_sample >= 0);
        CHECK(line.identity_valid);
        CHECK(line.input_stream_generation == 17);
        CHECK(line.decoder_instance_generation == 23);
        CHECK(line.samples_valid);
        CHECK(line.source_line_time_valid);
        CHECK(line.row_completion_time_valid);
        CHECK(line.row_completion_time_estimate > line.source_line_time_estimate);
        CHECK(std::abs(line.source_line_time_estimate -
                       (kT0 + (line.line_grid_sample - 11.5) / kFs)) < 1e-9);
        CHECK(line.completion_line_index >= line.decoder_line_index);
        CHECK(line.completion_line_index - line.decoder_line_index ==
              (comb ? (tv == &kPalTv ? 2u : 1u) : 0u));
        // This fixture has no colour burst or sync dropout: the metadata must say so.
        CHECK(!line.colour_valid);
        CHECK(!line.pal_v_switched);
        CHECK(!line.holdover);
        lines.push_back({line.field_parity, line.field_sequence, line.picture_row, line.decoder_line_index,
                         line.stream_epoch, line.line_grid_sample, line.hsync_locked, line.holdover,
                         line.colour_valid, line.pal_v_switched, line.samples_valid,
                         line.input_stream_generation, line.decoder_instance_generation,
                         line.completion_line_index, line.source_line_time_estimate,
                         line.row_completion_time_estimate, line.source_line_time_valid,
                         line.row_completion_time_valid});
      }, LineSinkIdentity{17, 23, true});
      feed(fe, signal);
      const DecoderStats st = fe.stats();
      CHECK(st.acquisitions == 1 && st.losses == 0);
      CHECK(lines.size() > 200);
      bool ordered = !lines.empty();
      for (size_t i = 1; i < lines.size(); ++i) {
        const SeenLine &a = lines[i - 1], &b = lines[i];
        ordered &= b.decoder_line_index > a.decoder_line_index;
        ordered &= b.line_grid_sample > a.line_grid_sample;
        if (a.field_sequence == b.field_sequence) {
          ordered &= a.field_parity == b.field_parity;
          ordered &= b.picture_row == a.picture_row + 1;
          ordered &= b.decoder_line_index == a.decoder_line_index + 1;
        } else {
          ordered &= b.field_sequence > a.field_sequence;
          ordered &= b.field_parity != a.field_parity;
          ordered &= b.picture_row == 0;
        }
      }
      CHECK(ordered);
      CHECK(!frames.empty());
      std::map<uint64_t, int64_t> last_row_by_field;
      for (const SeenLine &line : lines)
        last_row_by_field[line.field_sequence] = std::max(last_row_by_field[line.field_sequence], line.picture_row);
      int fields_with_final_row = 0;
      for (const auto &field : last_row_by_field)
        fields_with_final_row += field.second == tv->std.window.lines - 1;
      CHECK(fields_with_final_row >= 1);  // the comb tail must drain the final active row before field reuse
      if (shown(ordered))
        std::fprintf(stderr, "  %s, %s: %zu completed lines, %zu frames; row metadata ordered\n",
                     tv->std.name, comb ? "comb" : "notch", lines.size(), frames.size());
    }
  }
}

// Installing a no-op LineSink must not change the existing frame callback's pixels or frame count.
static void notch_reports_missing_ring_samples() {
  FilterColour filter(kFs);
  LineDrawer drawer(720, kFs, filter);
  drawer.set_std(kNtsc);
  SampleRings empty_ring;
  LineInfo line;
  line.ls = 10000.0;
  line.k = 0;
  line.field = 0;
  std::vector<uint32_t> row(720, 0xdeadbeefu);
  CHECK(!drawer.draw(row.data(), empty_ring, line, DrawParams{1.0f, -1.0f, 0.0f, 0.0}));
  CHECK(row.front() == 0xff000000u);
  CHECK(row.back() == 0xff000000u);
}

static void separator_preserves_missing_sample_and_pal_metadata() {
  for (const Tv *tv : kBothTv) {
    FilterColour filter(kFs);
    LineSeparator sep(kFs, 720, filter);
    sep.set_std(tv->std);
    SampleRings empty_ring;
    const int lag = tv == &kPalTv ? 2 : 1;
    std::vector<uint32_t> row(720);
    LineSeparator::Place completed;
    bool emitted = false;
    for (int k = 0; k <= lag; ++k) {
      LineSeparator::Place at;
      at.field = 0; at.k = k; at.epoch = 7; at.field_sequence = 11;
      at.decoder_line_index = static_cast<uint64_t>(k);
      at.input_stream_generation = 3; at.decoder_instance_generation = 4;
      at.line_grid_sample = 10000.0 + k * kFs * tv->std.T_us * 1e-6;
      CHECK(!sep.take(empty_ring, at.line_grid_sample, at, 1.0f, LevelPair{-1.0f, 0.0f}));
      LineColour colour;
      colour.v_switched = (tv == &kPalTv) && (k % 2) == 0;
      sep.refer(colour);
      emitted = sep.draw(row.data(), &completed);
      if (k < lag) CHECK(!emitted);
    }
    CHECK(emitted);
    CHECK(completed.k == 0);
    CHECK(!completed.samples_valid);
    CHECK(!completed.colour_valid);
    CHECK(row.front() == 0xff000000u);
    CHECK(completed.pal_v_switched == (tv == &kPalTv));

    // forget() must discard all delayed candidates; the next emission belongs wholly to the new epoch.
    sep.forget();
    emitted = false;
    for (int k = 0; k <= lag; ++k) {
      LineSeparator::Place at;
      at.field = 0; at.k = k; at.epoch = 8; at.field_sequence = 12;
      at.decoder_line_index = static_cast<uint64_t>(100 + k);
      at.input_stream_generation = 5; at.decoder_instance_generation = 6;
      at.line_grid_sample = 20000.0 + k * kFs * tv->std.T_us * 1e-6;
      CHECK(!sep.take(empty_ring, at.line_grid_sample, at, 1.0f, LevelPair{-1.0f, 0.0f}));
      sep.refer(LineColour{});
      emitted = sep.draw(row.data(), &completed);
      if (k < lag) CHECK(!emitted);
    }
    CHECK(emitted);
    CHECK(completed.k == 0 && completed.epoch == 8 && completed.field_sequence == 12);
    CHECK(completed.input_stream_generation == 5 && completed.decoder_instance_generation == 6);
    CHECK(!completed.samples_valid);
  }
}

static std::map<std::pair<uint64_t, int64_t>, double> source_times_for(double fs_in, size_t block_size,
                                                                        const Signal &signal) {
  std::map<std::pair<uint64_t, int64_t>, double> times;
  FrontEnd fe(fs_in, 0, [](const Frame &) {}, DecoderOpts{}, PictureOpts{},
              [&](const CompletedLine &line) {
                CHECK(line.source_line_time_valid);
                CHECK(line.row_completion_time_valid);
                CHECK(std::abs(line.source_line_time_estimate -
                               (kT0 + (line.line_grid_sample - 11.5) / kFs)) < 1e-9);
                times[{line.field_sequence, line.picture_row}] = line.source_line_time_estimate;
              });
  std::vector<float> block;
  for (size_t at = 0; at < signal.d.size(); at += block_size) {
    const size_t count = std::min(block_size, signal.d.size() - at);
    block.assign(signal.d.begin() + at, signal.d.begin() + at + count);
    const double last_output = static_cast<double>(at + count - 1);
    // For 40 MS/s, the halfband output's final sample is centred 11 raw-IQ samples after 2*last_output.
    const double t_end = fs_in >= 2 * kFs
                             ? kT0 + (2.0 * last_output + 11.0) / (2 * kFs)
                             : kT0 + last_output / kFs;
    fe.decode(block, t_end);
  }
  return times;
}

static void source_time_is_invariant_to_rate_and_block_size() {
  const Signal signal = moving_stripes(0.24);
  const auto reference = source_times_for(kFs, 2048, signal);
  const auto at_20_large = source_times_for(kFs, 4096, signal);
  const auto at_40_small = source_times_for(2 * kFs, 2048, signal);
  const auto at_40_large = source_times_for(2 * kFs, 4096, signal);
  CHECK(!reference.empty());
  CHECK(reference.size() == at_20_large.size());
  CHECK(reference.size() == at_40_small.size());
  CHECK(reference.size() == at_40_large.size());
  for (const auto &entry : reference) {
    for (const auto *candidate : {&at_20_large, &at_40_small, &at_40_large}) {
      const auto it = candidate->find(entry.first);
      CHECK(it != candidate->end());
      if (it != candidate->end()) CHECK(std::abs(it->second - entry.second) < 1e-9);
    }
  }
}

static void runtime_generation_change_discards_pending_comb_rows() {
  const Signal signal = moving_stripes(0.24, kPalTv);
  PictureOpts picture; picture.comb = true;
  std::vector<std::pair<uint64_t, uint64_t>> generations;
  bool changed = false;
  FrontEnd fe(kFs, 0, [](const Frame &) {}, DecoderOpts{}, picture,
              [&](const CompletedLine &line) {
                generations.emplace_back(line.input_stream_generation, line.decoder_instance_generation);
                if (changed) CHECK(line.input_stream_generation == 32);
              }, LineSinkIdentity{31, 41, true});
  feed(fe, signal, [&](size_t at) {
    if (!changed && at >= signal.d.size() / 2) {
      fe.set_line_sink_identity({32, 41, true});
      changed = true;
    }
  });
  CHECK(changed);
  bool saw_new = false, stale_after_new = false;
  for (const auto &g : generations) {
    if (g.first == 32) saw_new = true;
    if (saw_new && g.first == 31) stale_after_new = true;
    CHECK(g.second == 41);
    CHECK(g.first == 31 || g.first == 32);
  }
  CHECK(saw_new);
  CHECK(!stale_after_new);
}

static void an_unused_line_sink_is_pixel_neutral() {
  const Signal signal = moving_stripes(0.24);
  for (const bool comb : {false, true}) {
    PictureOpts picture;
    picture.comb = comb;
    const std::vector<Picture> baseline = frames_of(signal, picture);
    std::vector<std::vector<uint8_t>> with_sink;
    std::vector<LineTimes> with_times;
    FrontEnd fe(kFs, 0, [&](const Frame &f) {
      if (f.finished()) {
        with_sink.emplace_back(f.data, f.data + static_cast<size_t>(f.width) * f.height * 4);
        with_times.push_back(f.times);
      }
    }, DecoderOpts{}, picture, [](const CompletedLine &) {});
    feed(fe, signal);
    bool same = baseline.size() == with_sink.size() && baseline.size() == with_times.size();
    for (size_t i = 0; same && i < baseline.size(); ++i) {
      same &= baseline[i].px == with_sink[i];
      same &= baseline[i].times.t_first == with_times[i].t_first;
      same &= baseline[i].times.t_last == with_times[i].t_last;
    }
    CHECK(same);
    if (shown(same))
      std::fprintf(stderr, "  %s: %zu frames unchanged with an unused line sink\n",
                   comb ? "comb" : "notch", with_sink.size());
  }
}

// Two independent FrontEnds must keep their own line/field flywheels, comb history and callback identity.
// Interleave their decode calls to model two decoder workers sharing a host without sharing decoder state.
static void independent_frontends_keep_independent_decoder_state() {
  const Signal ntsc = video(0.28, [](int64_t line) { return line * 0.0002; }, nullptr, kNtscTv);
  const Signal pal = video(0.28, [](int64_t line) { return -line * 0.00015; }, nullptr, kPalTv);
  PictureOpts ntsc_picture;
  PictureOpts pal_picture;
  pal_picture.comb = true;

  const auto standalone = [](const Signal &signal, const PictureOpts &picture) {
    std::vector<std::vector<uint8_t>> frames;
    FrontEnd fe(kFs, 0, [&](const Frame &f) {
      if (f.finished())
        frames.emplace_back(f.data, f.data + static_cast<size_t>(f.width) * f.height * 4);
    }, DecoderOpts{}, picture);
    feed(fe, signal);
    return std::pair{std::move(frames), fe.stats()};
  };
  const auto ntsc_reference = standalone(ntsc, ntsc_picture);
  const auto pal_reference = standalone(pal, pal_picture);

  std::vector<std::vector<uint8_t>> ntsc_frames, pal_frames;
  size_t ntsc_lines = 0, pal_lines = 0;
  FrontEnd ntsc_fe(kFs, 0, [&](const Frame &f) {
    if (f.finished())
      ntsc_frames.emplace_back(f.data, f.data + static_cast<size_t>(f.width) * f.height * 4);
  }, DecoderOpts{}, ntsc_picture, [&](const CompletedLine &line) {
    CHECK(line.identity_valid && line.input_stream_generation == 101 &&
          line.decoder_instance_generation == 201);
    CHECK(!line.pal);
    ++ntsc_lines;
  }, LineSinkIdentity{101, 201, true});
  FrontEnd pal_fe(kFs, 0, [&](const Frame &f) {
    if (f.finished())
      pal_frames.emplace_back(f.data, f.data + static_cast<size_t>(f.width) * f.height * 4);
  }, DecoderOpts{}, pal_picture, [&](const CompletedLine &line) {
    CHECK(line.identity_valid && line.input_stream_generation == 102 &&
          line.decoder_instance_generation == 202);
    CHECK(line.pal);
    ++pal_lines;
  }, LineSinkIdentity{102, 202, true});

  std::vector<float> ntsc_block, pal_block;
  constexpr size_t kBlock = 4096;
  for (size_t at = 0; at < ntsc.d.size() || at < pal.d.size(); at += kBlock) {
    if (at < ntsc.d.size()) {
      const size_t count = std::min(kBlock, ntsc.d.size() - at);
      ntsc_block.assign(ntsc.d.begin() + at, ntsc.d.begin() + at + count);
      ntsc_fe.decode(ntsc_block, kT0 + static_cast<double>(at + count - 1) / kFs);
    }
    if (at < pal.d.size()) {
      const size_t count = std::min(kBlock, pal.d.size() - at);
      pal_block.assign(pal.d.begin() + at, pal.d.begin() + at + count);
      pal_fe.decode(pal_block, kT0 + static_cast<double>(at + count - 1) / kFs);
    }
  }

  const DecoderStats ntsc_stats = ntsc_fe.stats(), pal_stats = pal_fe.stats();
  CHECK(ntsc_stats.acquisitions == 1 && ntsc_stats.losses == 0);
  CHECK(pal_stats.acquisitions == 1 && pal_stats.losses == 0);
  CHECK(std::string_view(ntsc_stats.std_name) == kNtscTv.std.name);
  CHECK(std::string_view(pal_stats.std_name) == kPalTv.std.name);
  CHECK(ntsc_frames == ntsc_reference.first);
  CHECK(pal_frames == pal_reference.first);
  CHECK(ntsc_stats.frames == ntsc_reference.second.frames);
  CHECK(pal_stats.frames == pal_reference.second.frames);
  CHECK(ntsc_lines > 100 && pal_lines > 100);
}

int main() {
  completed_lines_keep_the_delayed_rows_metadata();
  notch_reports_missing_ring_samples();
  separator_preserves_missing_sample_and_pal_metadata();
  source_time_is_invariant_to_rate_and_block_size();
  runtime_generation_change_discards_pending_comb_rows();
  an_unused_line_sink_is_pixel_neutral();
  independent_frontends_keep_independent_decoder_state();
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
