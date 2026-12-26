// The info section (app/info_place.h): where the picture leaves room for it, and its figures, their words, order and
// colours. The Android app's InfoPlaceTest, and of InfoLineScenariosTest what is not drawing.
#include "app/info_place.h"

#include "checks.h"

using namespace kp::desk;

namespace {
constexpr float kFourThirds = 4.f / 3, kWide = 16.f / 9;

// In a window of w x h px at 2 px a dp, beginning at (left, 40): "columns 320 320", "line 112".
std::string place(float w, float h, float aspect, Fit fit = Fit::Fit, float scale = 1, float left = 0) {
  const Rect stage{left, 40, w, h};
  // (display/layout.cpp's layout(), which is another library's: the rule is the same few lines)
  float pw = w, ph = h;
  if (fit != Fit::Stretch) {
    if ((fit == Fit::Fit) == (w / h > aspect)) pw = h * aspect;
    else ph = w / aspect;
  }
  pw *= scale;
  ph *= scale;
  const InfoPlace p = info_place(stage, {left + (w - pw) / 2, 40 + (h - ph) / 2, pw, ph}, 2);
  char s[60];
  if (p.kind == InfoPlace::Kind::Columns) std::snprintf(s, sizeof s, "columns %.0f %.0f", p.left, p.right);
  else std::snprintf(s, sizeof s, "line %.0f", p.height);
  return s;
}

void where_it_goes() {
  // 800 x 360 dp: a 4:3 picture leaves 160 dp either side, a 16:9 one 80 dp; beside the menu as well
  SAME(place(1600, 720, kFourThirds), "columns 320 320");
  SAME(place(1600, 720, kFourThirds, Fit::Fit, 1, 500), "columns 320 320");
  SAME(place(1600, 720, kWide), "columns 160 160");
  // the bar is under the picture: a line in it, no higher than a line, or in all of it where it is lower
  SAME(place(1766, 1702, kWide), "line 112");
  SAME(place(1568, 980, kWide), "line 49");
  SAME(place(1568, 980, kFourThirds), "columns 130 130");
  // at 80 %: black all round, the bars beside it the wider
  SAME(place(1600, 720, kFourThirds, Fit::Fit, 0.8f), "columns 416 416");
  // no black, or too little of it: a line over the picture's foot
  SAME(place(1600, 720, kFourThirds, Fit::Stretch), "line 112");
  SAME(place(1600, 720, kFourThirds, Fit::Crop), "line 112");
  SAME(place(1600, 720, kFourThirds, Fit::Fit, 1.5f), "line 112");
  SAME(place(1600, 720, kWide, Fit::Fit, 1.1f), "line 112");
  SAME(place(1280, 720, kWide), "line 112");
}

// "R4 | 5769 MHz* | ...": the figures with a value; !, !! amber and red, * and ** the dimmer inks. / parts the two
// sides.
std::string figures(const WatchInfo *w, InfoDetail detail = InfoDetail::Full) {
  std::string s;
  InfoSide side = InfoSide::Channel;
  for (const InfoFigure &f : info_figures(w, detail)) {
    if (f.side != side) s += "/ ";
    side = f.side;
    if (!f.shown()) continue;
    s += f.label + f.value + f.unit + std::string(static_cast<size_t>(f.level), '!') +
         std::string(static_cast<size_t>(f.ink), '*') + " ";
  }
  return s;
}

WatchInfo watch() {
  WatchInfo w;
  w.channel = "F2";
  w.mhz = 5760;
  w.format = "NTSC";
  w.snr_a = 27.4;
  w.lock_percent = 95;
  w.usb_percent = 100;
  w.load = 30;
  w.rate_msps = 40;
  return w;
}

void what_it_says() {
  WatchInfo w = watch();
  SAME(figures(&w), "F2 5760 MHz* NTSC* / A 27 dB Lock 95% USB 100% CPU 30% 40 MS/s ");
  SAME(figures(&w, InfoDetail::Minimal), "F2 / A 27 dB Lock 95% ");
  SAME(figures(&w, InfoDetail::None), "");
  SAME(figures(nullptr), "/ ");
  // no picture: the channel and what is still measured
  w.format = "";
  w.snr_a.reset();
  w.lock_percent = 0;
  SAME(figures(&w), "F2 5760 MHz* / Lock 0%!! USB 100% CPU 30% 40 MS/s ");

  w = watch();
  w.snr_b = 18.6;
  w.using_antenna = 1;  // Best: the one waiting is dimmed
  w.offset_mhz = -2.42;
  w.gain_db = 30;
  w.fell_back = true;
  w.rate_msps = 20;
  w.usb_percent = 98;
  w.load = 97;
  SAME(figures(&w),
       "F2 5760 MHz* −2.4 MHz!* NTSC* / A 27 dB** B 19 dB Lock 95% USB 98%! CPU 97%!! 20 MS/s! Gain 30 dB ");
  w.using_antenna = 0;
  SAME(figures(&w, InfoDetail::Minimal), "F2 / A 27 dB B 19 dB** Lock 95% ");

  // a loss of half a percent that goes on (UsbLoss) shows in the figure's colour before it does in its number
  w = watch();
  w.usb_percent = 99;
  const std::string before = figures(&w);
  CHECK(before.find("USB 99% ") != std::string::npos);
  w.usb_loses = true;
  CHECK(figures(&w).find("USB 99%! ") != std::string::npos);

  // a USB 2 link measures no offset: its place says what the link is, in red
  w = watch();
  w.offset_mhz = 1.3;
  SAME(figures(&w), "F2 5760 MHz* +1.3 MHz* NTSC* / A 27 dB Lock 95% USB 100% CPU 30% 40 MS/s ");
  w.usb2 = true;
  SAME(figures(&w), "F2 5760 MHz* USB 2.0!!* NTSC* / A 27 dB Lock 95% USB 100% CPU 30% 40 MS/s ");

  // HDZero: the share of its blocks received corrupt, and no lock
  w = watch();
  w.hdzero = true;
  w.lock_percent.reset();
  w.format = "HDZero 720p60";
  for (const auto &[share, words] :
       {std::pair{0.0, "Corrupt 0%"}, {0.0004, "Corrupt <1%"}, {0.02, "Corrupt 2%!"}, {0.15, "Corrupt 15%!!"}}) {
    w.corrupt = share;
    SAME(figures(&w), std::string("F2 5760 MHz* HDZero 720p60* / A 27 dB ") + words + " USB 100% CPU 30% 40 MS/s ");
  }
}

void every_figure_keeps_its_place() {
  // the same figures in the same order whatever has a value now, but for what a watch may never have
  const auto ids = [](const WatchInfo *w) {
    std::vector<InfoFigure::Id> v;
    for (const InfoFigure &f : info_figures(w, InfoDetail::Full)) v.push_back(f.id);
    return v;
  };
  WatchInfo w = watch();
  const auto of_one = ids(&w);
  SAME(of_one.size(), size_t{9});
  CHECK(ids(nullptr) == of_one);
  w.offset_mhz = 1;
  w.format = "";
  w.lock_percent.reset();
  CHECK(ids(&w) == of_one);
  w.snr_b = 3;
  w.gain_db = 30;
  SAME(ids(&w).size(), size_t{11});
  for (const InfoFigure &f : info_figures(nullptr, InfoDetail::Full))
    CHECK(f.widest.empty() == (f.id == InfoFigure::Id::Format));
  // no two are of one rank: which gives way is never a toss-up
  const auto all = info_figures(&w, InfoDetail::Full);
  for (const auto &a : all)
    for (const auto &b : all) CHECK(a.id == b.id || a.rank != b.rank);
}

void where_there_is_no_room_the_least_give_way() {
  WatchInfo w = watch();
  w.snr_b = 19;
  w.gain_db = 30;
  std::vector<InfoFigure> link;
  for (const InfoFigure &f : info_figures(&w, InfoDetail::Full))
    if (f.side == InfoSide::Link) link.push_back(f);
  const std::vector<float> high(link.size(), 20);
  const auto kept = [&](float room) {
    std::string s;
    const auto in = info_room(link, high, 5, room);
    for (size_t i = 0; i < link.size(); i++)
      if (in[i]) s += link[i].label + link[i].value + " ";
    return s;
  };
  SAME(kept(170), "A 27 B 19 Lock 95 USB 100 CPU 30 40 Gain 30 ");  // 7 x 20 and 6 x 5
  SAME(kept(169), "A 27 B 19 Lock 95 USB 100 CPU 30 40 ");
  SAME(kept(130), "A 27 B 19 Lock 95 USB 100 40 ");
  SAME(kept(100), "A 27 B 19 Lock 95 USB 100 ");
  SAME(kept(70), "A 27 B 19 Lock 95 ");
  SAME(kept(20), "A 27 ");
  SAME(kept(19), "");
  CHECK(info_room({}, {}, 5, -1).empty());
}

void numbers_as_they_are_said() {
  const auto shares = [](auto... p) { return std::vector<std::string>{share_words(p)...}; };
  SAME(shares(0.0, 0.0004, 0.0049, 0.005, 0.0996, 0.15), (std::vector<std::string>{"0", "<1", "<1", "1", "10", "15"}));
  const auto offsets = [](auto... mhz) { return std::vector<std::string>{offset_words(mhz)...}; };
  SAME(offsets(1.26, -0.42, 0.04, -0.04), (std::vector<std::string>{"+1.3", "−0.4", "±0.0", "±0.0"}));
}
}  // namespace

int main() {
  where_it_goes();
  what_it_says();
  every_figure_keeps_its_place();
  where_there_is_no_room_the_least_give_way();
  numbers_as_they_are_said();
  return done("info_place_tests");
}
