// kp_noise_filter_tests: a signal's noise out of the level parts of the picture (noise_filter.h; ctest:
// "noise_filter.*"), through a whole front end: its colour's and its brightness's. (How far it goes by the bursts:
// burst_lock_tests.cpp.) Its checks and its signals are decoder_tests.h's.
//
//   kp_noise_filter_tests              every case; exits 1 if any fails
//   kp_noise_filter_tests NAME...      those cases alone (--list: their names), as ctest runs them: an entry a case
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <vector>

#include "cases.h"
#include "decoder_tests.h"
#include "filter_colour.h"
#include "line_separator.h"
#include "rings.h"

// The colour (NoiseFilter::colour). An FM signal's noise is strongest at the top of the band, where the colour is: flat
// colours are mottled while the sync still reads clean (over 50: the colour is not drawn calm).
// Bars of flat colour, each at another brightness, on a carrier 26 dB over the noise: the pixels of a bar's middle
// are under half as far from the bar's colour as without it, and the bars' colours are the ones sent as near as
// without. Across the bars' edges, and across an edge between two colours of one brightness, nothing of a colour
// has gone into the next: on either side the mean colour has no more of the other side's than without, to 2
// levels where the colours are 100 and more apart (it has less: the edge's feet are pulled in to their side).
// A clean signal's pictures are the same pictures with it and without.
static void a_signals_colour_noise_is_smoothed_where_the_picture_is_level() {
  constexpr int kWidth = 720, kRow0 = 100, kRow1 = 380, kBack = 12;
  constexpr PictureOpts kFiltered{.comb = true, .noise_filter = true};
  constexpr double kAbove = 1.5, kCnr = 26;
  const Tv &tv = kNtscTv;
  const auto px = [&](double us) {
    return static_cast<int>(std::lround((us - tv.std.window.start_us) / tv.std.window.width_us * kWidth));
  };
  // the mean red and blue against green of each column over the last pictures' middle rows, and from x0 to x1 how
  // far the pixels are from their column's (rms)
  struct Columns {
    std::vector<double> rg, bg;
    double off(const std::vector<Picture> &pics, int x0, int x1) const {
      double sum = 0, n = 0;
      for (size_t k = pics.size() - kBack; k < pics.size(); k++)
        for (int y = kRow0; y < kRow1; y++)
          for (int x = x0; x < x1; x++) {
            const uint8_t *c = &pics[k].px[4 * (static_cast<size_t>(y) * kWidth + x)];
            const double dr = c[0] - c[1] - rg[x], db = c[2] - c[1] - bg[x];
            sum += dr * dr + db * db;
            n++;
          }
      return std::sqrt(sum / n);
    }
  };
  const auto columns = [&](const std::vector<Picture> &pics) {
    Columns m{std::vector<double>(kWidth, 0.0), std::vector<double>(kWidth, 0.0)};
    for (size_t k = pics.size() - kBack; k < pics.size(); k++)
      for (int y = kRow0; y < kRow1; y++)
        for (int x = 0; x < kWidth; x++) {
          const uint8_t *c = &pics[k].px[4 * (static_cast<size_t>(y) * kWidth + x)];
          m.rg[x] += c[0] - c[1];
          m.bg[x] += c[2] - c[1];
        }
    for (int x = 0; x < kWidth; x++) m.rg[x] /= kBack * (kRow1 - kRow0), m.bg[x] /= kBack * (kRow1 - kRow0);
    return m;
  };
  // Two colours meet at the place `us`: within 1.5 us of it, how much more of the other side's colour q's mean
  // colour has than a's has, at most: levels along the way from its own side's colour to the other's. (The sides'
  // colours: a's, 5 us either side of the edge. A column's own: the one a's colour there is nearer to. At the
  // edge's feet, where a's colour is not a quarter of the way over: there a colour that spread shows, and an edge
  // a fraction of a pixel further along does not.)
  const auto bled = [&](const Columns &a, const Columns &q, double us) {
    double most = 0;
    for (int x = px(us - 1.5); x < px(us + 1.5); x++) {
      const auto from = [&](int side) { return std::hypot(a.rg[x] - a.rg[side], a.bg[x] - a.bg[side]); };
      const int left = px(us - 5), right = px(us + 5), own = from(left) < from(right) ? left : right;
      const int other = own == left ? right : left;
      const double wr = a.rg[other] - a.rg[own], wb = a.bg[other] - a.bg[own], step = std::hypot(wr, wb);
      // (how far over: under 0 where the edge overshoots, which is not the other side's colour either)
      const auto over = [&](const Columns &c) { return ((c.rg[x] - a.rg[own]) * wr + (c.bg[x] - a.bg[own]) * wb) / step; };
      if (over(a) > 0.25 * step) continue;
      most = std::max(most, std::max(over(q), 0.0) - std::max(over(a), 0.0));
    }
    return most;
  };
  struct Both {
    Watched as_is, filtered;
    bool whole;
  };
  const auto both = [&](const Signal &sig, double cnr) {
    const std::vector<cf> x = on_a_carrier(sig, cnr, kAbove);
    Both b{watch(x, kAbove, DecoderOpts{}, kComb), watch(x, kAbove, DecoderOpts{}, kFiltered), false};
    b.whole = b.as_is.pics.size() >= 30 && b.filtered.pics.size() == b.as_is.pics.size() && b.as_is.st.colour &&
              b.filtered.st.colour && b.as_is.st.sync_snr > 50 && b.as_is.st.filter_mhz == 0;
    return b;
  };

  const Both bars = both(bar_video(tv, 0.7), kCnr);
  bool ok = bars.whole;
  double noise_as_is = 0, noise_filtered = 0, edges = 0, sent_as_is = 0, sent_filtered = 0;
  if (ok) {
    const Columns a = columns(bars.as_is.pics), q = columns(bars.filtered.pics);
    for (int bar = 0; bar < 5; bar++) {
      const int x0 = px(kBar0 + kBarUs * bar + 2.5), x1 = px(kBar0 + kBarUs * bar + 7.5);
      const double na = a.off(bars.as_is.pics, x0, x1), nq = q.off(bars.filtered.pics, x0, x1);
      ok &= nq < 0.5 * na;
      noise_as_is += na / 5, noise_filtered += nq / 5;
      sent_as_is = std::max(sent_as_is, bar_drawn(bars.as_is.pics.back(), tv, bar).off);
      sent_filtered = std::max(sent_filtered, bar_drawn(bars.filtered.pics.back(), tv, bar).off);
    }
    for (int edge = 1; edge < 5; edge++) edges = std::max(edges, bled(a, q, kBar0 + kBarUs * edge));
    ok &= edges < 2 && sent_filtered < sent_as_is + 1;
  }
  CHECK(ok);

  // two colours of one brightness, meeting 36 us into the line
  constexpr double kMeet = 36;
  const Both level = both(colour_video(tv, 0.7, [](double us) {
    return us < kMeet ? Yuv{2.5, 0.5, 0} : Yuv{2.5, -0.4, -0.4};
  }), kCnr);
  double level_edge = 0, level_step = 0, level_noise_as_is = 0, level_noise_filtered = 0;
  bool kept = level.whole;
  if (kept) {
    const Columns a = columns(level.as_is.pics), q = columns(level.filtered.pics);
    level_edge = bled(a, q, kMeet);
    level_step = std::hypot(a.rg[px(kMeet - 5)] - a.rg[px(kMeet + 5)], a.bg[px(kMeet - 5)] - a.bg[px(kMeet + 5)]);
    level_noise_as_is = a.off(level.as_is.pics, px(kMeet - 12), px(kMeet - 3));
    level_noise_filtered = q.off(level.filtered.pics, px(kMeet - 12), px(kMeet - 3));
    kept = level_step > 100 && level_edge < 2 && level_noise_filtered < 0.5 * level_noise_as_is;
  }
  CHECK(kept);

  const std::vector<cf> clean = on_a_carrier(bar_video(tv, 0.4), 99, kAbove);
  const bool same = same_pictures(watch(clean, kAbove, DecoderOpts{}, kComb).pics, watch(clean, kAbove, DecoderOpts{}, kFiltered).pics);
  CHECK(same);
  if (shown(ok && kept && same))
    std::fprintf(stderr, "  bars 26 dB over the noise (sync snr %.0f): a bar's pixels off its colour %.1f as they "
                 "come, %.1f filtered; the bars off the colours sent %.1f and %.1f; across the bars' edges the mean "
                 "colour has %.2f more of the other side's at most. Two colours of one brightness, %.0f apart: "
                 "%.2f across their edge, pixels off %.1f and %.1f. A clean signal's pictures the same: %s\n",
                 bars.as_is.st.sync_snr, noise_as_is, noise_filtered, sent_as_is, sent_filtered, edges, level_step,
                 level_edge, level_noise_as_is, level_noise_filtered, same ? "yes" : "no");
}

// The brightness (NoiseFilter::brightness): its grain is turned down, in both standards. Flat colour on a carrier 26 dB
// over the noise has its pixels' brightness under 0.6 of as far from its mean as without, and not under 0.3
// (a grain is left). What is more than noise stays. On a grey picture in a colour, the left of it in bands of 20 rows
// 20 levels apart, the right of it with stripes of 2.3 MHz: every row's mean brightness is to half a level what it is
// without, so nothing of a band has gone down into the next, and the stripes have 0.95 of their size.
static void a_signals_grain_is_turned_down_where_there_is_no_detail() {
  constexpr int kWidth = 720, kRow0 = 100, kRow1 = 380;
  static constexpr size_t kBack = 16;
  constexpr PictureOpts kFiltered{.comb = true, .noise_filter = true};
  constexpr double kAbove = 1.5, kCnr = 26;
  // The last pictures' brightness over columns [x0, x1) of the middle rows: its mean, a pixel, and how far the
  // pixels are from it (rms). A field's rows and the next's lie a line apart: each kind of field by itself.
  struct Seen {
    std::vector<double> mean;  // [kind][row][column]
    double grain = 0;
  };
  const auto seen = [&](const std::vector<Picture> &pics, int x0, int x1) {
    const size_t w = static_cast<size_t>(x1 - x0), h = kRow1 - kRow0;
    Seen r{std::vector<double>(2 * h * w, 0.0)};
    const auto each = [&](auto f) {
      for (size_t k = pics.size() - kBack; k < pics.size(); k++)
        for (size_t y = 0; y < h; y++)
          for (size_t x = 0; x < w; x++) {
            const uint8_t *c = &pics[k].px[4 * ((y + kRow0) * kWidth + x + static_cast<size_t>(x0))];
            f(r.mean[(k % 2 * h + y) * w + x], 0.299 * c[0] + 0.587 * c[1] + 0.114 * c[2]);
          }
    };
    each([](double &m, double y) { m += y / (kBack / 2); });
    double sum = 0;
    each([&](double &m, double y) { sum += (y - m) * (y - m); });
    r.grain = std::sqrt(sum / static_cast<double>(kBack * h * w));
    return r;
  };
  const auto whole = [](const Watched &a, const Watched &q) {
    return a.pics.size() >= kBack + 4 && q.pics.size() == a.pics.size() && a.st.colour && q.st.colour &&
           a.st.sync_snr > 50 && a.st.filter_mhz == 0;
  };
  for (const Tv *tv : kBothTv) {
    const std::vector<cf> x = on_a_carrier(colour_video(*tv, 0.55, [](double) { return Yuv{2.5, 0.3, 0.2}; }), kCnr, kAbove);
    const Watched a = watch(x, kAbove, DecoderOpts{}, kComb), q = watch(x, kAbove, DecoderOpts{}, kFiltered);
    bool ok = whole(a, q);
    const double ga = ok ? seen(a.pics, 200, 520).grain : 0, gq = ok ? seen(q.pics, 200, 520).grain : 0;
    ok &= gq < 0.6 * ga && gq > 0.3 * ga;
    CHECK(ok);
    if (shown(ok)) std::fprintf(stderr, "  %s, flat colour 26 dB over the noise: grain %.2f, filtered %.2f\n", tv->std.name, ga, gq);
  }

  const std::vector<cf> x = on_a_carrier(coloured(0.55, 1.0, [](Signal &s, int64_t line, double start) {
    if (line % 525 % 263 / 20 % 2) {
      const auto at = [&](double us) { return std::min<int64_t>(static_cast<int64_t>(s.d.size()), std::llround(start + us * kUs)); };
      for (int64_t i = at(9.4); i < at(34); i++) s.d[static_cast<size_t>(i)] += 0.4f;
    }
    wave(s, start, 36, 62.0, 146, 0.5, 0);  // (whole cycles a line: the stripes stand upright)
  }), kCnr, kAbove);
  const Watched a = watch(x, kAbove, DecoderOpts{}, kComb), q = watch(x, kAbove, DecoderOpts{}, kFiltered);
  bool ok = whole(a, q);
  double rows = 0, step = 0, size = 0;
  if (ok) {
    constexpr int kFlat0 = 60, kFlat1 = 300, kStripes0 = 420, kStripes1 = 660;
    const auto row_means = [&](const Seen &v, int w) {
      std::vector<double> m(v.mean.size() / static_cast<size_t>(w), 0.0);
      for (size_t i = 0; i < v.mean.size(); i++) m[i / static_cast<size_t>(w)] += v.mean[i] / w;
      return m;
    };
    const std::vector<double> ma = row_means(seen(a.pics, kFlat0, kFlat1), kFlat1 - kFlat0),
                              mq = row_means(seen(q.pics, kFlat0, kFlat1), kFlat1 - kFlat0);
    for (size_t i = 0; i < ma.size(); i++) rows = std::max(rows, std::fabs(ma[i] - mq[i]));
    step = *std::max_element(ma.begin(), ma.end()) - *std::min_element(ma.begin(), ma.end());
    // the stripes' size: each row's swing about its mean, filtered against as it comes
    const Seen sa = seen(a.pics, kStripes0, kStripes1), sq = seen(q.pics, kStripes0, kStripes1);
    const std::vector<double> ra = row_means(sa, kStripes1 - kStripes0), rq = row_means(sq, kStripes1 - kStripes0);
    double both = 0, own = 0;
    for (size_t i = 0; i < sa.mean.size(); i++) {
      const size_t r = i / (kStripes1 - kStripes0);
      both += (sa.mean[i] - ra[r]) * (sq.mean[i] - rq[r]);
      own += (sa.mean[i] - ra[r]) * (sa.mean[i] - ra[r]);
    }
    size = both / own;
    ok = rows < 0.5 && step > 15 && step < 30 && size > 0.95 && size < 1.02;
  }
  CHECK(ok);
  if (shown(ok))
    std::fprintf(stderr, "  bands %.1f levels apart: a row's mean brightness other by %.2f at most; stripes of 2.3 MHz "
                 "%.3f of their size\n", step, rows, size);
}

// How far the filter goes is by the noise over the bursts (Burst::noise), and a clean burst has none, wherever in the
// line a camera begins and ends it: under 0.03 of its size, where the filter begins at 0.043, and its size is what was
// sent to 3 %. (Three cameras' bursts, and one that ends as soon as a test transmitter's.)
static void a_bursts_edges_are_no_noise() {
  constexpr float kSize = 0.3f;
  struct Camera {
    const Tv &tv;
    double from, to;  // its burst, us after the hsync's edge
  };
  for (const Camera &c : {Camera{kNtscTv, 5.18, 7.51}, Camera{kNtscTv, 5.33, 7.74}, Camera{kPalTv, 5.47, 7.58},
                          Camera{kNtscTv, 5.11, 7.25}}) {
    const double w = 2 * M_PI * c.tv.sub_hz / kFs;
    std::vector<float> d(4096, kBlank);
    constexpr double kStart = 1000.3;  // the line's, in samples
    for (size_t i = 0; i < d.size(); i++)
      if (const double us = (static_cast<double>(i) - kStart) / kUs; us >= c.from && us < c.to)
        d[i] += static_cast<float>(kSize * std::cos(w * static_cast<double>(i)));
    SampleRings rings;
    rings.put_raw(d.data(), d.size());
    rings.n = d.size();
    const FilterColour none(kFs);
    const std::unique_ptr<LineSeparator> sep = LineSeparator::make(none, false);
    sep->set_std(c.tv.std);
    const std::optional<Burst> b = sep->take(rings, kStart, {0, 0, 0, 1}, {+1, kBlank, c.tv.std.white * (kBlank - kTip)});
    const float size = b ? 2 * std::abs(b->mean) : 0, noise = b ? std::sqrt(b->noise) / std::abs(b->mean) : 1;
    const bool ok = noise < 0.03f && std::fabs(size / kSize - 1) < 0.03f;
    CHECK(ok);
    if (shown(ok))
      std::fprintf(stderr, "  %s, a clean burst from %.2f to %.2f us: its size %.3f of what was sent, its noise %.3f of it\n",
                   c.tv.std.name, c.from, c.to, size / kSize, noise);
  }
}

// Every case, in the order they are run in (cases.h; ctest has an entry for each: native/CMakeLists.txt).
static const TestCase kCases[] = {
    KP_CASE(a_signals_colour_noise_is_smoothed_where_the_picture_is_level),
    KP_CASE(a_signals_grain_is_turned_down_where_there_is_no_detail),
    KP_CASE(a_bursts_edges_are_no_noise),
};

int main(int argc, char **argv) {
  run_cases(kCases, argc, argv);
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
