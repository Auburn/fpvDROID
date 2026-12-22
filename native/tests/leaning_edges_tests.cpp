// The comb over frames (dsp/frame_comb.h), NTSC: an edge that leans by half a subcarrier cycle a line is drawn as
// brightness, not as a colour that turns over from frame to frame, over a picture that stands still, over one that moves
// and on a colour; a colour that moves leaves nothing behind; and a noisy signal is no grainier for it.
#include <array>

#include "cases.h"
#include "decoder_tests.h"

namespace {

constexpr double kLean = 0.5 / 3.579545;  // half a cycle of the subcarrier, us: how far a leaning edge goes a line

// A signal in colour whose picture is paint(us, y, field): the place us microseconds after the hsync's edge on line y
// of the frame (both fields' lines counted, from the first of the vertical interval), in the field'th field sent.
Signal frame_video(double seconds, const std::function<Yuv(double, int, int64_t)> &paint) {
  const Tv &tv = kNtscTv;
  const double sub = 2 * M_PI * tv.sub_hz / kFs;
  return video(seconds, on_the_grid, [&](Signal &s, int64_t line, double start) {
    const auto at = [&](double us) {
      return std::min(static_cast<int64_t>(s.d.size()), static_cast<int64_t>(std::llround(start + us * kUs)));
    };
    for (int64_t i = at(tv.burst0); i < at(tv.burst1); i++)
      s.d[i] += static_cast<float>(0.5 * (kBlank - kTip) * std::cos(sub * i));
    // (a field is an odd number of half lines, so a line's first half line in its field is its line in the frame)
    const int y = static_cast<int>(2 * line % tv.per_field);
    for (int64_t i = at(tv.pic0); i < at(tv.pic1); i++) {
      // (the mean over the sample: a hard edge would lie on the samples otherwise, up to half of one off its place and
      // each frame differently)
      Yuv c{};
      for (const double off : {-0.375, -0.125, 0.125, 0.375}) {
        const Yuv q = paint((static_cast<double>(i) + off - start) / kUs, y, 2 * line / tv.per_field);
        c.y += q.y / 4, c.u += q.u / 4, c.v += q.v / 4;
      }
      s.d[i] = static_cast<float>(c.y - c.u * std::cos(sub * i) + c.v * std::sin(sub * i));
    }
  }, tv);
}

// An OSD's strokes from 20 to 40 us: a white one 0.3 us wide in every 2 us, black either side, that leans by kLean a
// line of the field for 16 of them and begins again. Is this place on one, and is it white or black there?
enum class Osd { none, white, black };
Osd stroke(double us, int y) {
  if (us < 20 || us >= 40) return Osd::none;
  const double across = std::fmod(us - 20 + 4 - (y / 2 % 16) * kLean, 2.0);
  return across < 0.15 || (across >= 0.45 && across < 0.6) ? Osd::black : across < 0.45 ? Osd::white : Osd::none;
}

// How much of a colour a stretch of the pictures has that turns over from each frame to the next (two fields on), in
// levels: the mean over the pictures after `from` of red's and blue's difference against green's.
double turning(const std::vector<Picture> &pics, size_t from, double us0, double us1) {
  const PictureWindow &w = kNtsc.window;
  const auto px = [&](double us) { return static_cast<int>(std::lround((us - w.start_us) / w.width_us * 720)); };
  double sum = 0;
  size_t n = 0;
  for (size_t i = from; i + 2 < pics.size(); i++)
    for (int y = 100; y < 380; y++)
      for (int x = px(us0); x < px(us1); x++) {
        const uint8_t *a = pics[i].px.data() + (static_cast<size_t>(y) * 720 + x) * 4;
        const uint8_t *b = pics[i + 2].px.data() + (static_cast<size_t>(y) * 720 + x) * 4;
        sum += std::abs((a[0] - a[1]) - (b[0] - b[1])) + std::abs((a[2] - a[1]) - (b[2] - b[1]));
        n += 2;
      }
  return n ? sum / static_cast<double>(n) : 1e9;
}

// 17 levels of colour turning over and 12 from grey, on green 22; without the frame before 58 and 42, on green 58. (Not
// none: a line's start is read to a part of a sample, so its detail does not turn over by quite half a turn.)
void leaning_strokes_stay_white() {
  // the picture behind: grey, darker and lighter in waves of 6 us, which move so many us a field; and the colour that
  // is on it, strokes and all
  struct Behind {
    const char *what;
    double us_a_field;
    Yuv colour;
  };
  static constexpr Behind kBehind[] = {
      {"grey, still", 0, {}}, {"grey, moving", 0.2, {}}, {"green, still", 0, {0, -0.3, -0.4}}};
  for (const Behind &b : kBehind) {
    const Signal s = frame_video(0.4, [&](double us, int y, int64_t field) {
      const Osd o = stroke(us, y);
      const double grey = 2.2 + 0.5 * std::sin(2 * M_PI * (us - b.us_a_field * static_cast<double>(field)) / 6);
      return Yuv{o == Osd::white ? 4.6 : o == Osd::black ? 0.3 : grey, b.colour.u, b.colour.v};
    });
    const std::vector<Picture> pics = frames_of(s, kComb);
    CHECK(pics.size() > 14);
    if (pics.size() <= 14) continue;
    const double turns = turning(pics, 8, 21, 39), tint = stretch(pics.back(), 21, 39, kNtsc).tint;
    const bool ok = turns < 25 && (b.colour.u != 0 || tint < 20);
    CHECK(ok);
    if (shown(ok))
      std::fprintf(stderr, "  leaning strokes over a picture (%s): %.1f levels of colour turning over, %.1f from grey\n",
                   b.what, turns, tint);
  }
}

// A green block on a grey as bright, going right by 1 us a field, 2 us a frame, so behind it is a stretch where the frame
// before was green. That is grey at once, and the block is as green as it was throughout: a wide one, which a place has
// for four frames, and a narrow one, which it has for one (so what was there two frames ago is there again).
void a_colour_that_moves_leaves_nothing_behind() {
  const auto left = [](int64_t field) { return 14 + static_cast<double>(field % 24); };
  for (const double wide : {8.0, 1.5}) {
    const Signal s = frame_video(0.4, [&](double us, int, int64_t field) {
      const bool in = us >= left(field) && us < left(field) + wide;
      return Yuv{2.2, in ? -0.5 : 0, in ? -0.7 : 0};
    });
    const std::vector<Picture> pics = frames_of(s, kComb);
    CHECK(pics.size() > 14);
    double worst_behind = 0, least_in = 1e9;
    int seen = 0;
    for (size_t i = 8; i < pics.size(); i++) {
      // (which field a picture is: by when its first line was taken)
      const int64_t field = static_cast<int64_t>((pics[i].times.t_first - kT0) * kNtsc.field_hz());
      if (field % 24 < 3) continue;  // (it has just begun again on the left)
      const double l = left(field);
      worst_behind = std::max(worst_behind, stretch(pics[i], l - 1.8, l - 2 + std::min(wide, 2.0) - 0.4, kNtsc).tint);
      least_in = std::min(least_in, stretch(pics[i], l + 0.4, l + wide - 0.4, kNtsc).tint);
      seen++;
    }
    const bool ok = seen >= 8 && worst_behind < 4 && least_in > 60;
    CHECK(ok);
    if (shown(ok))
      std::fprintf(stderr, "  a green block %.1f us wide moving, %d pictures: where it was the frame before %.1f levels from "
                   "grey at most, in it %.1f at least\n", wide, seen, worst_behind, least_in);
  }
}

// How grainy a stretch of a picture's brightness is, in levels: how far a pixel is from the mean of the two beside it (rms).
double grain(const Picture &p, double us0, double us1) {
  const PictureWindow &w = kNtsc.window;
  const auto px = [&](double us) { return static_cast<int>(std::lround((us - w.start_us) / w.width_us * 720)); };
  double sum = 0;
  size_t n = 0;
  for (int y = 100; y < 380; y++)
    for (int x = px(us0); x < px(us1); x++, n++) {
      const uint8_t *q = p.px.data() + (static_cast<size_t>(y) * 720 + x) * 4;
      const auto bright = [&](int at) { return 0.299 * q[4 * at] + 0.587 * q[4 * at + 1] + 0.114 * q[4 * at + 2]; };
      const double d = bright(0) - (bright(-1) + bright(1)) / 2;
      sum += d * d;
    }
  return std::sqrt(sum / static_cast<double>(n));
}

// A level grey with noise on its carrier: what the noise turns over in the colour band stays in the colour, and the
// brightness is as grainy as the comb over three lines alone leaves it (1.63 and 2.96 levels). Without a floor under what
// is taken for turned over it is 1.88 and 3.27, and with one that does not follow the noise the second is 3.21.
void a_noisy_signal_is_no_grainier() {
  const Signal grey = colour_video(kNtscTv, 0.4, [](double) { return Yuv{2.2, 0, 0}; });
  struct Case {
    float noise;
    double most;
  };
  for (const Case &c : {Case{0.1f, 1.75}, Case{0.4f, 3.1}}) {
    const std::vector<Picture> pics = frames_of(faded(grey, 0, 0.4, 1.f, c.noise), kComb);
    CHECK(pics.size() > 14);
    double sum = 0;
    for (size_t i = 8; i < pics.size(); i++) sum += grain(pics[i], 15, 55);
    const double mean = sum / static_cast<double>(pics.size() - 8);
    const bool ok = mean < c.most;
    CHECK(ok);
    if (shown(ok)) std::fprintf(stderr, "  a level grey, noise %.1f: %.2f levels of grain\n", static_cast<double>(c.noise), mean);
  }
}

}  // namespace

int main(int argc, char **argv) {
  static constexpr TestCase kCases[] = {
      KP_CASE(leaning_strokes_stay_white),
      KP_CASE(a_colour_that_moves_leaves_nothing_behind),
      KP_CASE(a_noisy_signal_is_no_grainier),
  };
  run_cases(kCases, argc, argv);
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
