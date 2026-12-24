// kp_colour_cells_tests: a noisy signal's colour in cells of the picture, by themselves (colour_cells.h; ctest:
// "colour_cells.*"), on rows made here. (In the whole decoder: weak_signal_tests.cpp, a_noisy_signal_keeps_its_colour.)
//
//   kp_colour_cells_tests              every case; exits 1 if any fails
//   kp_colour_cells_tests NAME...      those cases alone (--list: their names), as ctest runs them: an entry a case
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <vector>

#include "cases.h"
#include "colour_cells.h"
#include "decoder_tests.h"

constexpr int kWidth = 720, kRows = 240, kBefore = 56, kAfter = 24;  // (the separator's margins)
constexpr float kScale = 0.8f;  // the row's units to U and V's

// Fields of a picture whose colour is at(field, row, x) (U and V), with noise of rms sd on each of the two, of so many
// pixels' width: as the colour filter leaves it, 5 pixels alike. The cells have every second pixel of it.
struct Fields {
  ColourCells<Lanes32> cells;
  Noise noise{0x9e3779b97f4a7c15ull};
  std::function<cf(int, int, int)> at;
  double sd;
  int field = 0;
  std::vector<cf> out;    // the picture's rows as they were drawn, U and V, at every second pixel
  Fields(std::function<cf(int, int, int)> at_, double sd_) : at(std::move(at_)), sd(sd_), out(kWidth * kRows) {
    cells.set_width(kWidth);
  }
  void next() {
    std::vector<float> u((kBefore + kWidth + kAfter) / 2), v(u.size());
    for (int k = 0; k < kRows; k++) {
      cf n{};
      for (size_t i = 0; i < 2 * u.size(); i++) {
        if (i % 5 == 0) {
          const auto [a, b] = noise.normal2(sd);
          n = cf(static_cast<float>(a), static_cast<float>(b));
        }
        const cf z = (at(field, k, static_cast<int>(i) - kBefore) + n) / kScale;
        if (i % 2 == 0) u[i / 2] = z.real(), v[i / 2] = z.imag();
      }
      cells.smooth(&u[kBefore / 2], &v[kBefore / 2], kScale, static_cast<float>(2 * sd * sd / (kScale * kScale)),
                   static_cast<uint64_t>(field) + 1, k, k > 0);
      for (int x = 0; x < kWidth; x += 2)
        out[static_cast<size_t>(k) * kWidth + x] = kScale * cf(u[(kBefore + x) / 2], v[(kBefore + x) / 2]);
    }
    field++;
  }
  // How far the last field drawn is from want(row, x), rms, over rows and pixels [.., ..).
  double off(const std::function<cf(int, int)> &want, int row0 = 0, int row1 = kRows, int x0 = 0,
             int x1 = kWidth) const {
    double sum = 0;
    for (int k = row0; k < row1; k++)
      for (int x = x0; x < x1; x += 2) sum += std::norm(out[static_cast<size_t>(k) * kWidth + x] - want(k, x));
    return std::sqrt(sum / ((row1 - row0) * (x1 - x0) / 2));
  }
  cf mean(int row0, int row1, int x0, int x1) const {
    cf sum{};
    for (int k = row0; k < row1; k++)
      for (int x = x0; x < x1; x += 2) sum += out[static_cast<size_t>(k) * kWidth + x];
    return sum / static_cast<float>((row1 - row0) * (x1 - x0) / 2);
  }
};

// Four broad bars of colour under noise half as large again as the colours: a tenth of the noise is left in the bars'
// middles after ten fields (0.09), the colours have three quarters of their strength and more (0.78: they are drawn
// paler the less sure they are), and the bars are where they were: the colour changes from one bar's to the next
// within 20 pixels. The field before says as much as the rows above do: at the top of the picture, where there are
// few of those, less of the first field's noise is left by the tenth (0.83 of it).
static void a_noisy_picture_keeps_its_colours() {
  static const cf kBars[4] = {{0.15f, 0.1f}, {-0.1f, 0.2f}, {0.05f, -0.15f}, {-0.15f, -0.1f}};
  const auto bars = [](int, int, int x) { return kBars[std::clamp(x, 0, kWidth - 1) / (kWidth / 4)]; };
  Fields f(bars, 0.2);
  const auto at_the_top = [&] {
    return f.off([&](int, int) { return f.mean(0, 6, 24, kWidth / 4 - 24); }, 0, 6, 24, kWidth / 4 - 24);
  };
  f.next();
  const double first = at_the_top();
  for (int i = 1; i < 10; i++) f.next();
  const double tenth = at_the_top();
  double noise = 0, strength = 1, edge = 0;
  for (int b = 0; b < 4; b++) {
    const int x0 = b * kWidth / 4 + 24, x1 = (b + 1) * kWidth / 4 - 24;
    const cf m = f.mean(0, kRows, x0, x1);
    noise = std::max(noise, f.off([&](int, int) { return m; }, 0, kRows, x0, x1));
    strength = std::min<double>(strength, (m * std::conj(kBars[b])).real() / std::norm(kBars[b]));
    if (b < 3) {
      const int at = (b + 1) * kWidth / 4;
      edge = std::max<double>(edge, std::abs(f.mean(0, kRows, at + 16, at + 24) - f.mean(0, kRows, at + 40, at + 80)) /
                                        std::abs(kBars[b + 1] - kBars[b]));
    }
  }
  const bool ok = noise < 0.11 * 0.283 && strength > 0.72 && edge < 0.15 && tenth < 0.9 * first;
  CHECK(ok);
  if (shown(ok))
    std::fprintf(stderr,
                 "  noise larger than the colours: %.3f of it left (rms), the colours at %.2f and over, %.2f of the step "
                 "still to go 16 to 24 pixels past an edge; at the top %.2f of the first field's noise\n",
                 noise / 0.283, strength, edge, tenth / first);
}

// The light changes: the whole picture goes from one colour to another at once (a red light flashing at 7 Hz, four
// fields a flash). By the second field after it, nine tenths of the way.
static void a_change_of_the_light_is_followed() {
  const cf kA{0.05f, -0.05f}, kB{-0.05f, 0.25f};
  Fields f([&](int field, int, int) { return field < 12 ? kA : kB; }, 0.1);
  for (int i = 0; i < 12; i++) f.next();
  double way[2];
  for (double &w : way) {
    f.next();
    w = ((f.mean(0, kRows, 0, kWidth) - kA) * std::conj(kB - kA)).real() / std::norm(kB - kA);
  }
  const bool ok = way[0] > 0.7 && way[1] > 0.9;
  CHECK(ok);
  if (shown(ok))
    std::fprintf(stderr, "  the light changes: %.3f of the way in the first field, %.3f in the second\n", way[0],
                 way[1]);
}

// A weak spell, clean fields between, which do not come here, and another weak spell, in another colour: nothing of the
// first one's is left in it, its first field is what it is with no spell before. (A row's last field was taken for the
// one before, however long ago it was: the second spell began in the first one's colours.) After one field missed, what
// was there two fields ago still counts.
static void what_a_row_had_long_ago_is_forgotten() {
  const cf kA{0.1f, 0.15f}, kB{-0.1f, -0.15f};
  const auto way = [&](int before, int missed) {  // how much of kB the first field has after `before` fields of kA
    Fields f([&](int field, int, int) { return field < before ? kA : kB; }, 0.3);
    for (int i = 0; i < before; i++) f.next();
    f.field += missed;
    f.next();
    return (f.mean(0, kRows, 0, kWidth) * std::conj(kB)).real() / std::norm(kB);
  };
  const double none = way(0, 0), long_ago = way(12, 40), just_now = way(12, 1);
  const bool ok = none > 0.5 && std::fabs(long_ago - none) < 0.03 && just_now < 0.6 * none;
  CHECK(ok);
  if (shown(ok))
    std::fprintf(stderr,
                 "  another colour 40 fields after a weak spell: %.2f of its strength in the first field, %.2f with no "
                 "spell before; 1 field after it %.2f\n", long_ago, none, just_now);
}

// A row with next to no noise is left as it is, fine detail and all; and where there is noise alone, nothing of it is
// drawn as strong colour.
static void little_noise_leaves_the_detail_and_noise_alone_is_pale() {
  const auto fine = [](int, int k, int x) {
    return cf(0.1f + 0.1f * std::sin(static_cast<float>(x) * 0.7f),
              k % 2 ? 0.1f : -0.1f * std::cos(static_cast<float>(x) * 0.45f));
  };
  Fields f(fine, 0.002);
  for (int i = 0; i < 4; i++) f.next();
  const double off = f.off([&](int k, int x) { return fine(0, k, x); });
  Fields g([](int, int, int) { return cf{}; }, 0.4);
  for (int i = 0; i < 10; i++) g.next();
  const double left = g.off([](int, int) { return cf{}; });
  const bool ok = off < 0.02 && left < 0.1 * 0.566;
  CHECK(ok);
  if (shown(ok))
    std::fprintf(stderr,
                 "  fine detail with next to no noise: %.4f off (rms; it is 0.1 high); noise alone: %.3f of it left\n",
                 off, left / 0.566);
}

// Every case, in the order they are run in (cases.h; ctest has an entry for each: native/CMakeLists.txt).
static const TestCase kCases[] = {
    KP_CASE(a_noisy_picture_keeps_its_colours),
    KP_CASE(a_change_of_the_light_is_followed),
    KP_CASE(what_a_row_had_long_ago_is_forgotten),
    KP_CASE(little_noise_leaves_the_detail_and_noise_alone_is_pale),
};

int main(int argc, char **argv) {
  run_cases(kCases, argc, argv);
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
