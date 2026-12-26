// The whole way of the picture on a real window, the menu beside it: the radio (a recording played by
// native/tools/sim_receiver.cpp), the decoder's strips into Screen, a docked menu made with ui/. For a look at how they
// do together, and to measure it:
//
//   desk_slice FILE.cs16 MHZ [--hdz]                 a window to try. M: the menu, F11: full screen, V: Vsync, Esc: end
//   ... --measure [--seconds N] [--rounds N] [--only NAMES]    by itself, N seconds of each: a table at its end
//                                                    (NAMES: "menu closed;slider moving")
//       --monitor N    on that one (0: the main one)      --active   takes the keyboard, as any window that is opened
//       --drag         and is dragged by its title bar and its corner with the system's own pointer (3 s each); not
//                      while someone uses the computer
//   ... --offscreen WxH [--scale S] [--gpu N]        no window: the same drawing into a texture, by GPU 1, 2 ...,
//                                                    -1 Windows' own renderer (0: the first there is)
//   ... --shots FOLDER                               what was presented, read back, and what is on the screen, as PNGs
//   ... --check N                                    every Nth present held against compose_reference, all of it
//
// In --measure the window lies over the others and does not take the keyboard. A present is timed around the Display
// itself, by a Display that stands in front of the real one (Watched).
#include <SDL3/SDL.h>

#include <windows.h>

#include <timeapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "app/json.h"
#include "app/radio_status.h"
#include "app/status_words.h"
#include "app/text.h"
#include "display/screen.h"
#include "imgui.h"
#include "log.h"
#include "platform/platform.h"
#include "radio.h"
#include "ui/host.h"
#include "ui/png.h"
#include "ui/sdl_input.h"
#include "ui/widgets.h"

using namespace kp::desk;

namespace {

double now_s() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// The value a part q of the way up v; 0 for none
double at_part(std::vector<double> v, double q) {
  if (v.empty()) return 0;
  const size_t k = std::min(v.size() - 1, static_cast<size_t>(q * static_cast<double>(v.size())));
  std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(k), v.end());
  return v[k];
}
double most(const std::vector<double> &v) { return v.empty() ? 0 : *std::max_element(v.begin(), v.end()); }
double mean(const std::vector<double> &v) {
  double s = 0;
  for (const double x : v) s += x;
  return v.empty() ? 0 : s / static_cast<double>(v.size());
}

double seconds_of(const FILETIME &f) {
  return static_cast<double>(uint64_t(f.dwHighDateTime) << 32 | f.dwLowDateTime) * 1e-7;
}
double cpu_of(HANDLE thread) {
  FILETIME made, ended, kernel, user;
  return thread && GetThreadTimes(thread, &made, &ended, &kernel, &user) ? seconds_of(kernel) + seconds_of(user) : 0;
}
double cpu_of_process() {
  FILETIME made, ended, kernel, user;
  return GetProcessTimes(GetCurrentProcess(), &made, &ended, &kernel, &user) ? seconds_of(kernel) + seconds_of(user)
                                                                             : 0;
}

// ---- what is counted, by whichever thread it happens on, until the main thread takes it ----
struct Counts {
  std::vector<double> present_t;          // when each was over
  std::vector<double> draw_ms;            // from its first picture() or present() until it was handed over
  std::vector<double> present_ms;         // ... the present alone
  std::vector<double> room_ms;            // waited for the display before it: wait_room()
  std::vector<double> strip_ms;           // each of the decoder's parts: given to Screen -> handed over
  std::vector<double> shown_ms;           // ... -> expected on the screen
  std::vector<double> ui_ms;              // each piece of the menu's image given to the display
  std::vector<double> frame_ms, hand_ms;  // of the menu, the main thread's: built and rasterised; given to Screen
  int strips = 0, skipped = 0, lost = 0;
  int direct = 0, composited = 0, unknown = 0;  // presents, by what path() said
  double drawn = 0;                             // windows' worth of pixels
};

struct Watch {
  std::mutex m;
  Counts c;
  struct Part {
    double t;    // when it was given to Screen
    int y0, y1;  // its lines
  };
  std::vector<Part> waiting;  // those not presented yet
  std::atomic<HANDLE> render_thread{nullptr};
  std::string shot;  // where the next present is to be written
  int check_every = 0;
  std::string check_folder;
  int checked = 0, wrong = 0;
  int worst = 0;  // of 255, the largest difference of any pixel

  // (just before Screen is given it: the render thread may be at it before post() is back)
  void strip(int y0, int y1) {
    const std::lock_guard l(m);
    c.strips++;
    if (waiting.size() < 10000) waiting.push_back({now_s(), y0, y1});
  }
  Counts take() {
    const std::lock_guard l(m);
    return std::exchange(c, {});
  }
};

class Watched final : public Display {
public:
  Watched(std::unique_ptr<Display> real, Watch &w, int width, int height)
      : _d(std::move(real)), _w(w), _width(width), _height(height) {}

  const char *name() const override { return _d->name(); }
  bool resize(int width, int height) override {
    _width = width, _height = height;
    return _d->resize(width, height);
  }
  void set_vsync(bool on) override { _d->set_vsync(on); }
  bool wait_room(int timeout_ms) override {
    const double t = now_s();
    const bool room = _d->wait_room(timeout_ms);
    _waited += (now_s() - t) * 1e3;
    return room;
  }
  double due(double now) override { return _d->due(now); }
  void picture(const uint8_t *rgbx, int width, int height, int y0, int y1) override {
    begun();
    {
      const std::lock_guard l(_w.m);
      std::erase_if(_w.waiting, [&](const Watch::Part &p) {
        if (p.y0 < y0 || p.y1 > y1) return false;
        _taken.push_back(p.t);
        return true;
      });
    }
    if (_w.check_every) keep(_picture, rgbx, width, height, size_t(width) * 4, {0, y0, width, y1});
    _d->picture(rgbx, width, height, y0, y1);
  }
  void layer(std::shared_ptr<const kp::PictureLayer> l) override {
    if (_w.check_every && l != _layer) _layer = l;
    _d->layer(std::move(l));
  }
  void card(const uint8_t *rgbx, int width, int height) override {
    if (_w.check_every) keep(_card, rgbx, width, height, size_t(width) * 4, {0, 0, width, height});
    _d->card(rgbx, width, height);
  }
  void ui(const uint8_t *rgba, int width, int height, size_t stride, const RectI *changed, int n) override {
    if (_w.check_every)
      for (int i = 0; i < (n < 0 ? 1 : n); i++) {
        keep(_ui, rgba, width, height, stride, n < 0 ? RectI{0, 0, width, height} : changed[i]);
        _ui_untold.push_back(n < 0 ? RectI{0, 0, width, height} : changed[i]);
      }
    const double t = now_s();
    _d->ui(rgba, width, height, stride, changed, n);
    const std::lock_guard l(_w.m);
    _w.c.ui_ms.push_back((now_s() - t) * 1e3);
  }
  Presented present(const Composition &c, const RectI *changed, int n) override {
    begun();
    const double t0 = now_s();
    const Presented p = _d->present(c, changed, n);
    const double t1 = now_s(), from = std::exchange(_begun, 0);
    {
      const std::lock_guard l(_w.m);
      Counts &k = _w.c;
      if (p.result == Presented::Result::Skipped) k.skipped++;
      if (p.result == Presented::Result::Lost) k.lost++;
      if (p.result == Presented::Result::Ok) {
        k.present_t.push_back(t1);
        k.draw_ms.push_back((t1 - from) * 1e3);
        k.present_ms.push_back((t1 - t0) * 1e3);
        const Path way = _d->path();
        (way == Path::Direct ? k.direct : way == Path::Composited ? k.composited : k.unknown)++;
        double part = n < 0 ? 1 : 0;
        for (int i = 0; i < n; i++)
          part += double(changed[i].width()) * changed[i].height() / std::max(1., double(_width) * _height);
        k.drawn += part;
        k.room_ms.push_back(std::exchange(_waited, 0));
        for (const double t : _taken) {
          k.strip_ms.push_back((p.t - t) * 1e3);
          if (p.expected > 0) k.shown_ms.push_back((p.expected - t) * 1e3);
        }
        _taken.clear();
      }
    }
    if (p.result == Presented::Result::Ok) {
      // (the menu's image goes up in pieces, and the window hears of them when the last one is up)
      std::erase_if(_ui_untold, [&](const RectI &r) {
        return n < 0 || std::any_of(changed, changed + n, [&](const RectI &k) { return k.with(r) == k; });
      });
      look_at(c);
    }
    return p;
  }
  int64_t shown_at(uint64_t id) override { return _d->shown_at(id); }
  bool gives_shown_times() const override { return _d->gives_shown_times(); }
  float refresh_hz() override { return _d->refresh_hz(); }
  Path path() override { return _d->path(); }
  bool read_back(std::vector<uint8_t> &rgbx, int &width, int &height) override {
    return _d->read_back(rgbx, width, height);
  }

private:
  struct Image {
    std::vector<uint8_t> px;
    int width = 0, height = 0;
    Pixels ref() const { return {px.empty() ? nullptr : px.data(), width, height}; }
  };
  void begun() {
    if (_begun <= 0) _begun = now_s();
  }
  static void keep(Image &m, const uint8_t *px, int width, int height, size_t stride, RectI r) {
    if (m.width != width || m.height != height) {
      m = {std::vector<uint8_t>(size_t(width) * height * 4), width, height};
      r = {0, 0, width, height};
    }
    r = r.cut({0, 0, width, height});
    for (int y = r.y0; y < r.y1; y++)
      std::copy_n(px + size_t(y) * stride + size_t(r.x0) * 4, size_t(r.width()) * 4,
                  &m.px[(size_t(y) * width + r.x0) * 4]);
  }

  // The present just made, read back: as a PNG where one was asked for, and held against the reference.
  void look_at(const Composition &c) {
    std::string shot;
    {
      const std::lock_guard l(_w.m);
      shot.swap(_w.shot);
    }
    const bool check = _w.check_every && ++_presents % _w.check_every == 0 && _ui_untold.empty();
    if (shot.empty() && !check) return;
    std::vector<uint8_t> got;
    int width = 0, height = 0;
    if (!_d->read_back(got, width, height)) {
      std::printf("nothing to be read back\n");
      return;
    }
    if (!shot.empty()) save(shot, got, width, height);
    if (!check) return;
    Image layer;
    if (_layer) {
      layer = {std::vector<uint8_t>(size_t(_layer->width) * _layer->height * 4), _layer->width, _layer->height};
      uint64_t seen = 0;
      _layer->changes(seen, [&](int lo, int hi, const uint8_t *px) {
        std::copy_n(px, size_t(hi - lo) * layer.width * 4, &layer.px[size_t(lo) * layer.width * 4]);
      });
    }
    std::vector<uint8_t> want;
    compose_reference(c, _picture.ref(), layer.ref(), _card.ref(), _ui.ref(), want);
    int worst = 0, off = 0, x = 0, y = 0;
    if (got.size() != want.size())
      worst = 255;
    else
      for (size_t i = 0; i < got.size(); i++)
        if (const int d = std::abs(int(got[i]) - want[i]); i % 4 != 3 && d > 2) {
          off++;
          if (d > worst) worst = d, x = int(i / 4 % size_t(width)), y = int(i / 4 / size_t(width));
        }
    const std::lock_guard l(_w.m);
    _w.checked++;
    _w.worst = std::max(_w.worst, worst);
    if (!worst) return;
    std::printf("present %d is not what it should be: %d values off, most %d at %d, %d (%d x %d; %d x %d wanted)\n",
                _presents, off, worst, x, y, width, height, c.width, c.height);
    if (!_w.wrong++ && !_w.check_folder.empty()) {
      save(_w.check_folder + "/wrong_got.png", got, width, height);
      if (got.size() == want.size()) save(_w.check_folder + "/wrong_want.png", want, width, height);
    }
  }
  static void save(const std::string &path, const std::vector<uint8_t> &px, int width, int height) {
    const bool ok = write_png(path, px.data(), width, height, size_t(width) * 4, 3);
    std::printf("%s %s\n", ok ? "wrote" : "could not write", path.c_str());
  }

  std::unique_ptr<Display> _d;
  Watch &_w;
  int _width, _height, _presents = 0;
  double _begun = 0, _waited = 0;
  std::vector<double> _taken;  // when the parts were given to Screen that the next present brings
  Image _picture, _card, _ui;
  std::vector<RectI> _ui_untold;
  std::shared_ptr<const kp::PictureLayer> _layer;
};

// What the system shows of the window's inside, the desktop's own drawing of it included, as a PNG
void save_screen(HWND window, const std::string &path) {
  RECT r{};
  POINT at{};
  GetClientRect(window, &r);
  ClientToScreen(window, &at);
  const int w = r.right, h = r.bottom;
  HDC screen = GetDC(nullptr), mine = CreateCompatibleDC(screen);
  BITMAPINFO info{};
  info.bmiHeader.biSize = sizeof info.bmiHeader;
  info.bmiHeader.biWidth = w, info.bmiHeader.biHeight = -h;  // (line 0 at the top)
  info.bmiHeader.biPlanes = 1, info.bmiHeader.biBitCount = 32;
  void *bits = nullptr;
  if (HBITMAP bitmap = CreateDIBSection(mine, &info, DIB_RGB_COLORS, &bits, nullptr, 0)) {
    const HGDIOBJ before = SelectObject(mine, bitmap);
    BitBlt(mine, 0, 0, w, h, screen, at.x, at.y, SRCCOPY);
    GdiFlush();
    std::vector<uint8_t> px(size_t(w) * h * 4, 255);
    const uint8_t *from = static_cast<const uint8_t *>(bits);
    for (size_t i = 0; i < px.size(); i += 4) px[i] = from[i + 2], px[i + 1] = from[i + 1], px[i + 2] = from[i];
    std::printf("%s %s\n", write_png(path, px.data(), w, h, size_t(w) * 4, 3) ? "wrote" : "could not write",
                path.c_str());
    SelectObject(mine, before);
    DeleteObject(bitmap);
  }
  DeleteDC(mine);
  ReleaseDC(nullptr, screen);
}

// ---- the menu ----
struct Menu {
  Settings s;
  Tab tab = Tab::Signal;
  float width_dp = 480;
  std::string status, figures;
  bool live = false;
  Spectrum spectrum;
  // of the last frame
  ui::Box gain_slider;
  bool gain_let_go = false, signal_changed = false, picture_changed = false;

  static constexpr double kLoMhz = 5635, kHiMhz = 5955;

  // In the window's pixels: down its left side; and a button and a line of figures over the picture's top right corner.
  void build(float width, float height) {
    using namespace ui;
    gain_let_go = signal_changed = picture_changed = false;
    gain_slider = {};
    const Box all{0, 0, dp(width_dp), height};
    Surface menu("menu", {0, 0, all.w + dp(3), height});
    fill(all, 0, skin::rgba(11, 12, 15));
    const Box in = all.in(dp(12), dp(10));
    dot(in.x + dp(10), in.y + dp(12), 8, live ? skin::kAccent : skin::kWarn);
    text({in.x + dp(24), in.y, in.w - dp(24), dp(24)}, status, kDetail, skin::kText2);
    const Box rail{in.x, in.y + dp(34), dp(122), dp(kTabs * 40 + 16)};
    card(rail);
    const Txt names[kTabs] = {Txt::tab_channel, Txt::tab_spectrum, Txt::tab_view,
                              Txt::tab_picture, Txt::tab_signal,   Txt::tab_dvr};
    for (int i = 0; i < kTabs; i++)
      if (rail_tab(raw(names[i]), {rail.x + dp(8), rail.y + dp(8) + float(i) * dp(40), rail.w - 2 * dp(8), dp(38)},
                   tr(names[i]), i == int(tab)))
        tab = Tab(i);
    spaced({rail.x + dp(10), rail.bottom() + dp(12), rail.w, dp(16)}, tr(Txt::app_name), {11, true}, skin::kText3,
           0.2f);
    const Box at{rail.right() + dp(10), rail.y, in.right() - rail.right() - dp(10), in.bottom() - rail.y};
    card(at);
    if (tab == Tab::Spectrum)
      spectrum_page(at);
    else if (tab == Tab::Picture)
      picture_page(at);
    else
      signal_page(at);
    ui::edge("edge", {all.right() - dp(3), 0, dp(6), height}, &width_dp, Settings::kMenuMin, Settings::kMenuMax);
    over_picture({all.right(), 0, width - all.right(), height});
  }

private:
  void over_picture(const ui::Box &at) {
    using namespace ui;
    const Box all = {at.right() - dp(300), at.y + dp(16), dp(284), dp(56)};
    if (all.x < at.x) return;
    Surface over("over the picture", all, true);
    text_over_picture(all.upto(dp(64)), status, kPicker, skin::kText, Align::Right);
    record_button("record", all.right_part(dp(56)), RecordSign::Record);
  }
  void signal_page(const ui::Box &at) {
    using namespace ui;
    Page p("signal", at.in(dp(1)));
    int rate = int(s.sample_rate), diversity = int(s.diversity), gain = s.gain_auto ? 0 : 1;
    if (p.choice(tr(Txt::sample_rate), tr(Txt::sample_rate_detail), 216,
                 {tr(Txt::choice_auto), tr(Txt::sample_rate_40), tr(Txt::sample_rate_20)}, &rate)) {
      s.sample_rate = RateChoice(rate);
      signal_changed = true;
    }
    p.line();
    if (p.choice(tr(Txt::diversity), tr(Txt::diversity_detail), 184,
                 {tr(Txt::diversity_best), tr(Txt::diversity_combine)}, &diversity)) {
      s.diversity = DiversityChoice(diversity);
      signal_changed = true;
    }
    p.line();
    signal_changed |= p.toggle(tr(Txt::offset_tune), tr(Txt::offset_tune_detail), &s.offset_tune);
    p.line();
    signal_changed |= p.toggle(tr(Txt::blind_spot_repair), tr(Txt::blind_spot_repair_detail), &s.blind_spot_repair);
    p.line();
    if (p.choice(tr(Txt::gain), tr(Txt::gain_detail), 170, {tr(Txt::choice_auto), tr(Txt::gain_manual)}, &gain)) {
      s.gain_auto = gain == 0;
      signal_changed = true;
    }
    if (p.shows("manual gain", !s.gain_auto)) {
      p.line();
      gain_slider = p.row(tr(Txt::manual_gain), tr(Txt::db, {int(std::lround(s.gain_db))}), 216, 38);
      const Slid slid = slider("manual gain", gain_slider, {0, Settings::kGainMax, 30, false, 1, 1}, &s.gain_db);
      gain_let_go = slid.done;
    }
    p.line();
    p.gap(12);
    p.words(figures);
  }
  void picture_page(const ui::Box &at) {
    using namespace ui;
    Page p("picture", at.in(dp(1)));
    const auto row = [&](Txt title, Txt detail, bool *on, bool line = true) {
      picture_changed |= p.toggle(tr(title), tr(detail), on);
      if (line) p.line();
    };
    row(Txt::vsync, Txt::vsync_detail, &s.vsync);
    row(Txt::comb_filter, Txt::comb_filter_detail, &s.comb);
    row(Txt::smooth_lines, Txt::smooth_lines_detail, &s.smooth_lines);
    row(Txt::hold_torn, Txt::hold_torn_detail, &s.hold_torn);
    row(Txt::auto_levels, Txt::auto_levels_detail, &s.auto_levels);
    row(Txt::noise_filter, Txt::noise_filter_detail, &s.noise_filter);
    row(Txt::weak_signal, Txt::weak_signal_detail, &s.weak_signal, false);
  }
  void spectrum_page(const ui::Box &at) {
    using namespace ui;
    Page p("spectrum", at.in(dp(1)), 12, 12);
    graph(p.take(300));
    p.gap(10);
    p.words(tr(Txt::spectrum_hint_picture));
  }

  void graph(const ui::Box &at) {
    using namespace ui;
    ImDrawList *d = ImGui::GetWindowDrawList();
    fill(at, skin::kTileRadius, skin::rgba(12, 13, 16));
    const float top = at.y + dp(10), bottom = at.bottom() - dp(24), least = -3, highest = 40;
    const auto y_of = [&](float db) {
      return std::clamp(bottom - (db - least) / (highest - least) * (bottom - top), top, bottom);
    };
    for (float db = 0; db < highest; db += 10)
      d->AddRectFilled({at.x, y_of(db)}, {at.right(), y_of(db) + 1}, skin::white(14));
    // one point a pixel: the highest of the bins in it
    std::vector<ImVec2> line;
    const skin::Colour bright = skin::alpha(skin::kAccent, 120), dim = skin::alpha(skin::kAccent, 10);
    const int n = int(at.w);
    for (int i = 0; i < n && !spectrum.db.empty(); i++) {
      const double mhz = kLoMhz + (kHiMhz - kLoMhz) * i / n, next = kLoMhz + (kHiMhz - kLoMhz) * (i + 1) / n;
      const int last = int(spectrum.db.size()) - 1;
      const int lo = std::clamp(int((mhz - spectrum.first_mhz) / spectrum.bin_mhz), 0, last),
                hi = std::clamp(int((next - spectrum.first_mhz) / spectrum.bin_mhz), lo, last);
      float db = spectrum.db[size_t(lo)];
      for (int k = lo; k <= hi; k++) db = std::max(db, spectrum.db[size_t(k)]);
      const float x = at.x + float(i), y = y_of(db);
      const skin::Colour c = skin::mix(dim, bright, (bottom - y) / (bottom - top));
      d->AddRectFilledMultiColor({x, y}, {x + 1, bottom}, c, c, dim, dim);
      line.push_back({x + 0.5f, y});
    }
    if (line.size() > 1) d->AddPolyline(line.data(), int(line.size()), skin::kAccent, dp_exact(1.4f));
    outline(at, skin::kTileRadius, skin::kStroke);
    for (int mhz = 5700; mhz + 10 < int(kHiMhz); mhz += 50)
      text_at(at.x + at.w * float((mhz - kLoMhz) / (kHiMhz - kLoMhz)), at.bottom() - dp(8), std::to_string(mhz), kSmall,
              skin::kText3, Align::Middle);
  }
};

// ---- the phases of --measure ----
struct Phase {
  const char *name;
  bool menu = false;
  Tab tab = Tab::Signal;
  bool graph = false, slide = false, sizes = false, full = false, vsync = false;
  enum class Drag { None, Title, Corner } drag = Drag::None;
};

struct Row {
  std::string name;
  int width = 0, height = 0;
  double seconds = 0, first_gap_ms = 0;  // the longest between two presents as it began
  Counts c;
  std::vector<double> top, bottom, slow, shown_top, shown_bottom;  // Screen::latency_json, a second each
  double process = 0, render = 0, main = 0, machine = 0;           // CPU: of one core; the machine's, of all
  float hz = 0;
  double held_ms = 0;  // the longest the main thread was away from tick()
};

struct Options {
  std::string file, folder, only;
  double mhz = 5769, seconds = 5;
  int rounds = 1;
  bool hdz = false, measure = false, active = false, drag = false, offscreen = false;
  int monitor = 0, gpu = 0, width = 1600, height = 900, check = 0;
  float scale = 1;
};

class App {
public:
  explicit App(const Options &o) : _o(o) {}
  int run();

private:
  static bool SDLCALL watch(void *me, SDL_Event *e) {
    static_cast<App *>(me)->at_once(*e);
    return true;
  }
  bool make_window();
  void at_once(const SDL_Event &e);
  void on_event(const SDL_Event &e);
  void resized();
  void tick();
  void frame(double now);
  void layout();
  void poll(double now);
  double next_wake() const;

  void open_menu(bool on);
  void full_screen(bool on);
  void vsync(bool on);
  void signal();
  void picture();

  void plan();
  void begin(const Phase &p, double now);
  void step(double now);
  void end(double now);
  void drag(Phase::Drag how);
  void mouse(uint32_t type, float x, float y);
  void table() const;
  void synthetic_spectrum();
  float scale() const { return _input ? _input->scale() : _o.scale; }
  float px(float v) const { return std::max(1.f, std::round(v * scale())); }

  const Options _o;
  Watch _watch;
  Menu _menu;
  UiHost _host;
  SDL_Window *_window = nullptr;
  HWND _hwnd = nullptr;
  std::unique_ptr<SdlInput> _input;
  std::unique_ptr<Screen> _screen;
  std::unique_ptr<kp::Radio> _radio;  // (its threads give Screen their pictures: it goes first)
  int _w = 0, _h = 0;
  bool _open = true, _full = false, _quit = false, _dirty = true, _in_tick = false, _in_frame = false;
  bool _graph = false;
  double _poll_t = 0, _graph_t = 0, _latency_t = 0, _tick_t = 0;
  std::string _latency;
  std::mt19937 _rng{5};
  std::vector<float> _floor;

  std::vector<Phase> _plan;
  size_t _at = 0;
  bool _begun = false, _counting = false, _held = false;  // (_held: the slider, by the made-up pointer)
  double _phase_t = 0, _count_t = 0, _step_t = 0;
  double _process0 = 0, _render0 = 0, _main0 = 0, _idle0 = 0, _all0 = 0;
  Row _row;
  std::vector<Row> _rows;
  std::thread _dragger;
  std::atomic<bool> _dragging{false};
};

bool App::make_window() {
  SDL_SetHint(SDL_HINT_WINDOWS_ERASE_BACKGROUND_MODE, "never");
  const bool quiet = _o.measure && !_o.active;
  if (quiet) SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, "0");
  if (!SDL_Init(SDL_INIT_VIDEO)) return false;
  int n = 0;
  SDL_DisplayID *monitors = SDL_GetDisplays(&n);
  if (_o.monitor >= n) return SDL_SetError("there are %d monitors", n);
  SDL_Rect area{};
  SDL_GetDisplayUsableBounds(monitors[_o.monitor], &area);
  SDL_free(monitors);
  const int w = std::min(_o.width, area.w - 60), h = std::min(_o.height, area.h - 100);
  SDL_PropertiesID p = SDL_CreateProperties();
  SDL_SetStringProperty(p, SDL_PROP_WINDOW_CREATE_TITLE_STRING, raw(Txt::app_name));
  SDL_SetNumberProperty(p, SDL_PROP_WINDOW_CREATE_X_NUMBER, area.x + (area.w - w) / 2);
  SDL_SetNumberProperty(p, SDL_PROP_WINDOW_CREATE_Y_NUMBER, area.y + (area.h - h) / 2 + 15);
  SDL_SetNumberProperty(p, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, w);
  SDL_SetNumberProperty(p, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, h);
  SDL_SetBooleanProperty(p, SDL_PROP_WINDOW_CREATE_RESIZABLE_BOOLEAN, true);
  SDL_SetBooleanProperty(p, SDL_PROP_WINDOW_CREATE_HIGH_PIXEL_DENSITY_BOOLEAN, true);
  SDL_SetBooleanProperty(p, SDL_PROP_WINDOW_CREATE_ALWAYS_ON_TOP_BOOLEAN, quiet);
  _window = SDL_CreateWindowWithProperties(p);
  SDL_DestroyProperties(p);
  if (!_window) return false;
  _hwnd = static_cast<HWND>(
      SDL_GetPointerProperty(SDL_GetWindowProperties(_window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
  _input = std::make_unique<SdlInput>(_window, _host);
  return true;
}

int App::run() {
  _putenv_s("KP_SIM_FILE", _o.file.c_str());
  _watch.check_every = _o.check;
  _watch.check_folder = _o.folder;
  _menu.s.gain_auto = false;  // (so that its slider is there)
  _menu.s.vsync = false;
  synthetic_spectrum();
  if (!_o.offscreen && !make_window()) return std::printf("no window: %s\n", SDL_GetError()), 77;
  _screen = std::make_unique<Screen>(
      [this](const NativeWindow &w, int width, int height, bool vsync, std::string &why) -> std::unique_ptr<Display> {
        auto d = make_display(w, width, height, vsync, why);
        if (!d) return nullptr;
        return std::make_unique<Watched>(std::move(d), _watch, width, height);
      },
      [this] {
        present_thread_starts();
        _watch.render_thread = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, GetCurrentThreadId());
      });
  _radio = std::make_unique<kp::Radio>([this](const kp::Frame &f) {
    _watch.strip(f.y0, f.y1);
    _screen->post(f);
  });
  try {
    _radio->open(-1);
  } catch (const std::exception &e) {
    std::printf("the radio: %s\n", e.what());
    return 1;
  }
  if (_o.offscreen) {
    kp::set_log_debug(true);  // (which GPU it is)
    _w = _o.width, _h = _o.height;
    _screen->attach({NativeWindow::Kind::Offscreen, reinterpret_cast<void *>(static_cast<intptr_t>(_o.gpu)), nullptr},
                    _w, _h);
  } else {
    _input->size(_w, _h);
    _screen->attach({NativeWindow::Kind::Win32, _hwnd, nullptr}, _w, _h);
    SDL_AddEventWatch(watch, this);
  }
  _screen->set_card_label("R4");
  layout();
  picture();
  signal();
  if (_o.measure) plan();
  while (!_quit) {
    const double now = now_s(), at = next_wake();
    const int ms = at <= now ? 0 : int(std::min(std::ceil((at - now) * 1e3), 100.));
    if (_window) {
      SDL_Event e;
      if (ms ? SDL_WaitEventTimeout(&e, ms) : SDL_PollEvent(&e)) do
          on_event(e);
        while (SDL_PollEvent(&e));
    } else {
      std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    }
    tick();
  }
  if (_dragger.joinable()) _dragger.join();
  if (_window) SDL_RemoveEventWatch(watch, this);
  _radio->close();
  _radio.reset();
  _screen.reset();
  _input.reset();
  if (_window) SDL_DestroyWindow(_window);
  if (!_o.offscreen) SDL_Quit();
  if (_o.measure) table();
  if (_o.check)
    std::printf("%d presents held against the reference, %d of them not right (most %d of 255 off)\n", _watch.checked,
                _watch.wrong, _watch.worst);
  return _watch.wrong ? 1 : 0;
}

// ---- the window ----

// As it happens, also from inside Windows' own loop, where the main thread is while the title bar or an edge is held:
// what is posted waits in the queue until that is over, and only a watch hears of it.
void App::at_once(const SDL_Event &e) {
  if (e.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) resized();
  if (e.type == SDL_EVENT_WINDOW_EXPOSED) {
    if (e.window.data1)
      tick();  // (SDL's timer in that loop)
    else
      _screen->redraw();
  }
}

void App::on_event(const SDL_Event &e) {
  if (_input->event(e)) return;
  switch (e.type) {
    case SDL_EVENT_QUIT:
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
      _quit = true;
      break;
    case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
      layout();
      break;
    case SDL_EVENT_KEY_DOWN:
      if (e.key.key == SDLK_ESCAPE)
        _full ? full_screen(false) : void(_quit = true);
      else if (e.key.key == SDLK_F11)
        full_screen(!_full);
      else if (e.key.key == SDLK_M)
        open_menu(!_open);
      else if (e.key.key == SDLK_V)
        vsync(!_menu.s.vsync);
      break;
    default:
      break;
  }
}

void App::resized() {
  int w = 0, h = 0;
  _input->size(w, h);
  if (w == _w && h == _h) return;
  _w = w, _h = h;
  _screen->resize(w, h);
  layout();
  if (_open && w > 0 && h > 0) frame(now_s());
}

void App::layout() {
  const float left = _open ? px(_menu.width_dp) : 0;
  _screen->set_stage({left, 0, float(_w) - left, float(_h)});
  _dirty = true;
}

void App::open_menu(bool on) {
  if (on == _open) return;
  _open = on;
  if (!on) {
    _host.leave_keyboard();
    _screen->set_ui(nullptr, 0, 0, 0, nullptr, 0);
  }
  layout();
}

void App::full_screen(bool on) {
  if (on == _full || !_window) return;
  _full = on;
  if (!SDL_SetWindowFullscreen(_window, on)) std::printf("full screen: %s\n", SDL_GetError());
}

void App::vsync(bool on) {
  _menu.s.vsync = on;
  picture();
  _dirty = true;
}

// ---- the radio ----

void App::picture() {
  const Settings &s = _menu.s;
  kp::PictureOpts p;
  p.comb = s.comb, p.smooth_lines = s.smooth_lines, p.hold_torn = s.hold_torn, p.auto_levels = s.auto_levels;
  p.noise_filter = s.noise_filter, p.follow_carrier = s.weak_signal;
  p.strips = !s.vsync;
  _radio->set_picture(p);
  _screen->set_vsync(s.vsync);
}

void App::signal() {
  const Settings &s = _menu.s;
  _radio->set_watch_rate(s.sample_rate == RateChoice::R20 ? 2 : 1, s.sample_rate == RateChoice::Auto);
  _radio->set_diversity(s.diversity == DiversityChoice::Best ? kp::Diversity::Best : kp::Diversity::Combine);
  _radio->set_offset_tuning(s.offset_tune);
  _radio->set_blind_spot_repair(s.blind_spot_repair);
  _radio->set_gain(s.gain_auto ? -1 : s.gain_db);
  _radio->watch(_o.mhz * 1e6, _o.hdz ? kp::Kind::Hdz : kp::Kind::Analog);
}

// ---- the main thread's turns ----

double App::next_wake() const {
  double at = std::min(_poll_t + 0.25, _latency_t + 0.05);
  if (_open) at = std::min(at, _dirty ? 0 : _host.wanted_at());
  if (_graph) at = std::min(at, _graph_t + 0.1);
  if (_o.measure) at = std::min(at, _step_t);
  return at;
}

void App::tick() {
  if (_in_tick) return;
  _in_tick = true;
  const double now = now_s();
  if (_tick_t > 0) _row.held_ms = std::max(_row.held_ms, (now - _tick_t) * 1e3);
  if (_o.measure && now >= _step_t) step(now);
  if (now >= _poll_t + 0.25) poll(now);
  if (now >= _latency_t + 0.05) {
    _latency_t = now;
    if (std::string s = _screen->latency_json(); s != _latency) {
      _latency = std::move(s);
      if (_counting)
        if (const auto j = Json::parse(_latency)) {
          _row.top.push_back((*j)["queued_top_ms"].num());
          _row.bottom.push_back((*j)["queued_bottom_ms"].num());
          _row.slow.push_back((*j)["queued_slow_ms"].num());
          _row.shown_top.push_back((*j)["expected_top_ms"].num());
          _row.shown_bottom.push_back((*j)["expected_bottom_ms"].num());
        }
    }
  }
  if (_graph && now >= _graph_t + 0.1) {
    _graph_t = std::max(_graph_t + 0.1, now - 0.1);
    synthetic_spectrum();
    _dirty = true;
  }
  if (_open && (_dirty || _host.wanted_at() <= now)) frame(now);
  _tick_t = now_s();
  _in_tick = false;
}

void App::frame(double now) {
  if (_in_frame || _w <= 0 || _h <= 0) return;
  _in_frame = true;
  _dirty = false;
  const float width = _menu.width_dp;
  const double t0 = now_s();
  const UiHost::Frame &f = _host.frame(_w, _h, scale(), now, [&] { _menu.build(float(_w), float(_h)); });
  const double t1 = now_s();
  if (!f.changed.empty()) _screen->set_ui(f.rgba, f.width, f.height, f.stride, f.changed.data(), int(f.changed.size()));
  const double t2 = now_s();
  {
    const std::lock_guard l(_watch.m);
    _watch.c.frame_ms.push_back((t1 - t0) * 1e3);
    if (!f.changed.empty()) _watch.c.hand_ms.push_back((t2 - t1) * 1e3);
  }
  if (_input) _input->after_frame();
  if (_menu.width_dp != width) layout();
  if (_menu.picture_changed) picture();
  if (_menu.signal_changed || (_menu.gain_let_go && !_o.measure)) signal();
  _in_frame = false;
}

void App::poll(double now) {
  _poll_t = now;
  const auto st = RadioStatus::parse(_radio->status_json());
  if (!st) return;
  const auto delay = PictureDelay::parse(_screen->latency_json());
  _menu.live = st->video && st->video->locked;
  _menu.status = channel_words("R4", _o.mhz, _o.hdz);
  if (_menu.live) _menu.status += kSep + picture_words(*st->video, st->snr_db, false);
  _menu.figures = figures_words(*st, delay ? &*delay : nullptr);
  const Screen::Status d = _screen->status();
  if (!_o.measure)
    SDL_SetWindowTitle(_window ? _window : nullptr,
                       (std::string(raw(Txt::app_name)) + kSep + d.display + kSep +
                        tr(d.path == Display::Path::Direct       ? Txt::picture_path_direct
                           : d.path == Display::Path::Composited ? Txt::picture_path_composited
                                                                 : Txt::picture_path_unknown) +
                        kSep + std::to_string(d.presents) + "/s" + kSep + _screen->trouble())
                           .c_str());
  if (_open) _dirty = true;
}

// Noise a few dB high with four signals in it, as the band picture has it: another one at each call.
void App::synthetic_spectrum() {
  Spectrum &s = _menu.spectrum;
  s.first_mhz = Menu::kLoMhz;
  s.bin_mhz = 0.25;
  const size_t n = size_t((Menu::kHiMhz - Menu::kLoMhz) / s.bin_mhz);
  _floor.resize(n);
  s.db.resize(n);
  std::normal_distribution<float> noise(0, 1);
  for (size_t i = 0; i < n; i++) {
    _floor[i] = 0.7f * _floor[i] + 0.9f * noise(_rng);
    const double mhz = s.first_mhz + double(i) * s.bin_mhz;
    double db = 1.5 + _floor[i];
    for (const auto &[at, high] : {std::pair{5658., 18.}, {5769., 31.}, {5843., 12.}, {5917., 24.}})
      db += high * std::exp(-std::pow((mhz - at) / 5.5, 4));
    s.db[i] = float(db);
  }
}

// ---- --measure ----

void App::plan() {
  _plan = {{.name = "menu closed"},
           {.name = "menu docked, still", .menu = true},
           {.name = "spectrum graph", .menu = true, .tab = Tab::Spectrum, .graph = true},
           {.name = "slider moving", .menu = true, .slide = true}};
  if (_window) {
    _plan.push_back({.name = "window resizing", .menu = true, .sizes = true});
    _plan.push_back({.name = "full screen", .full = true});
    _plan.push_back({.name = "full screen, graph", .menu = true, .tab = Tab::Spectrum, .graph = true, .full = true});
  }
  _plan.push_back({.name = "Vsync on", .vsync = true});
  _plan.push_back({.name = "Vsync on, graph", .menu = true, .tab = Tab::Spectrum, .graph = true, .vsync = true});
  if (_o.drag && _window) {
    _plan.push_back(
        {.name = "title bar held", .menu = true, .tab = Tab::Spectrum, .graph = true, .drag = Phase::Drag::Title});
    _plan.push_back(
        {.name = "corner dragged", .menu = true, .tab = Tab::Spectrum, .graph = true, .drag = Phase::Drag::Corner});
  }
  if (!_o.only.empty())
    std::erase_if(_plan, [&](const Phase &p) {
      return (";" + _o.only + ";").find(";" + std::string(p.name) + ";") == std::string::npos;
    });
  if (_plan.empty()) _quit = true;
  const std::vector<Phase> once = _plan;
  for (int i = 1; i < _o.rounds; i++) _plan.insert(_plan.end(), once.begin(), once.end());
}

void App::begin(const Phase &p, double now) {
  std::printf("%s\n", p.name);
  _begun = true;
  _counting = false;
  _phase_t = now;
  _row = {};
  _row.name = p.name;
  _watch.take();
  full_screen(p.full);
  _menu.tab = p.tab;
  open_menu(p.menu);
  if (_menu.s.vsync != p.vsync) vsync(p.vsync);
  _graph = p.graph;
  _graph_t = now;
  _dirty = true;
  if (p.drag != Phase::Drag::None) drag(p.drag);
}

// Each phase has a second to settle, the first one three (the radio's start); then it is counted.
void App::step(double now) {
  if (_at >= _plan.size()) {
    _quit = true;
    return;
  }
  const Phase &p = _plan[_at];
  if (!_begun) begin(p, now);
  _step_t = now + 1 / 240.;
  const double t = now - _phase_t, settle = p.drag != Phase::Drag::None ? 0.5 : _at ? 1 : 3;
  // (asked for at the two ends alone: with every core busy one such question may take 0.1 s)
  const auto machine = [](double &all, double &rest) {
    FILETIME idle, kernel, user;
    if (!GetSystemTimes(&idle, &kernel, &user)) return;
    all = seconds_of(kernel) + seconds_of(user), rest = seconds_of(idle);
  };
  if (!_counting && t >= settle) {
    _counting = true;
    machine(_all0, _idle0);
    const Counts before = _watch.take();
    for (size_t i = 1; i < before.present_t.size(); i++)
      _row.first_gap_ms = std::max(_row.first_gap_ms, (before.present_t[i] - before.present_t[i - 1]) * 1e3);
    _row.held_ms = 0;
    _count_t = now;
    _process0 = cpu_of_process(), _render0 = cpu_of(_watch.render_thread), _main0 = cpu_of(GetCurrentThread());
  }
  if (p.slide && _window) {  // held and moved to and fro, by the events a mouse would bring
    const ui::Box &at = _menu.gain_slider;
    if (at.w > 0) {
      const float x = at.x + at.w * float(0.5 + 0.4 * std::sin(t * 4));
      if (_counting && !_held)
        mouse(SDL_EVENT_MOUSE_BUTTON_DOWN, x, at.cy()), _held = true;
      else
        mouse(SDL_EVENT_MOUSE_MOTION, x, at.cy());
    }
  }
  if (p.sizes) {
    SDL_SetWindowSize(_window, int(1300 + 200 * std::sin(t * 2.3)), int(780 + 100 * std::sin(t * 3.1)));
    _step_t = now + 1 / 60.;
  }
  const bool over = p.drag != Phase::Drag::None ? t > 1 && !_dragging : t >= settle + _o.seconds;
  if (over) {
    double all = 0, rest = 0;
    machine(all, rest);
    _row.machine = 1 - (rest - _idle0) / std::max(all - _all0, 1e-9);
    if (std::exchange(_held, false)) mouse(SDL_EVENT_MOUSE_BUTTON_UP, _menu.gain_slider.cx(), _menu.gain_slider.cy());
    end(now);
  }
}

// The pointer at x, y (the window's pixels), or its left button, by the event a mouse would bring
void App::mouse(uint32_t type, float x, float y) {
  const float d = SDL_GetWindowPixelDensity(_window);
  SDL_Event e{};
  e.type = type;
  if (type == SDL_EVENT_MOUSE_MOTION) {
    e.motion.windowID = SDL_GetWindowID(_window);
    e.motion.x = x / d, e.motion.y = y / d;
  } else {
    e.button.windowID = SDL_GetWindowID(_window);
    e.button.button = SDL_BUTTON_LEFT;
    e.button.down = type == SDL_EVENT_MOUSE_BUTTON_DOWN;
    e.button.clicks = 1;
    e.button.x = x / d, e.button.y = y / d;
  }
  SDL_PushEvent(&e);
}

void App::end(double now) {
  Row &r = _row;
  r.c = _watch.take();
  r.seconds = now - _count_t;
  r.width = _w, r.height = _h;
  r.process = (cpu_of_process() - _process0) / r.seconds;
  r.render = (cpu_of(_watch.render_thread) - _render0) / r.seconds;
  r.main = (cpu_of(GetCurrentThread()) - _main0) / r.seconds;
  r.hz = _screen->status().refresh_hz;
  if (const std::string why = _screen->trouble(); !why.empty()) std::printf("  the display: %s\n", why.c_str());
  _rows.push_back(r);
  if (!_o.folder.empty()) {
    std::string screen;
    {
      const std::lock_guard l(_watch.m);
      std::string name = r.name;
      std::replace_if(name.begin(), name.end(), [](char c) { return c == ' ' || c == ','; }, '_');
      _watch.shot = _o.folder + "/" + name + ".png";
      if (_window) screen = _o.folder + "/" + name + "_screen.png";
    }
    // (only with the window over all others: what else lies on the desktop is nobody's business)
    if (!screen.empty() && !_o.active) save_screen(_hwnd, screen);
    // (a present comes a few hundred times a second; reading one back takes some time, which no phase is to have)
    _screen->redraw();
    for (int i = 0; i < 200; i++) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
      const std::lock_guard l(_watch.m);
      if (_watch.shot.empty()) break;
    }
  }
  _begun = false;
  _at++;
  _step_t = 0;
}

// The system's own pointer takes the title bar, or the bottom right corner, and moves about with it: the main thread is
// in Windows' loop for as long. From a thread of its own, since that loop does not come back.
void App::drag(Phase::Drag how) {
  LASTINPUTINFO last{sizeof last, 0};
  GetLastInputInfo(&last);
  if (!_dragger.joinable() && GetTickCount() - last.dwTime < 15000) {  // (after the first drag that is its own)
    std::printf("  someone is using the computer: not dragged\n");
    return;
  }
  if (_dragger.joinable()) _dragger.join();
  _dragging = true;
  _dragger = std::thread([this, how] {
    const auto wait = [](int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); };
    wait(300);
    RECT r{}, client{};
    POINT before{}, from{};
    GetWindowRect(_hwnd, &r);
    GetClientRect(_hwnd, &client);
    ClientToScreen(_hwnd, reinterpret_cast<POINT *>(&client.right));
    GetCursorPos(&before);
    if (how == Phase::Drag::Title)
      from = {r.left + (r.right - r.left) / 3, r.top + 14};
    else
      from = {client.right + 2, client.bottom + 2};
    const HWND front = GetForegroundWindow();
    SetCursorPos(from.x, from.y);
    wait(30);
    // nothing is pressed unless it is this window that would get it, and there
    const LRESULT part = SendMessageW(_hwnd, WM_NCHITTEST, 0, MAKELPARAM(from.x, from.y));
    if (WindowFromPoint(from) != _hwnd || part != (how == Phase::Drag::Title ? HTCAPTION : HTBOTTOMRIGHT)) {
      std::printf("  the pointer is not on it (%lld): not dragged\n", static_cast<long long>(part));
    } else {
      INPUT press{}, release{};
      press.type = release.type = INPUT_MOUSE;
      press.mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
      release.mi.dwFlags = MOUSEEVENTF_LEFTUP;
      SendInput(1, &press, sizeof press);
      for (int i = 0; i < 375; i++) {
        const double t = i * 0.008;
        SetCursorPos(from.x + int(120 * std::sin(t * 4)), from.y + int(60 * std::sin(t * 5.3)));
        wait(8);
      }
      SetCursorPos(from.x, from.y);
      SendInput(1, &release, sizeof release);
      wait(50);
    }
    SetCursorPos(before.x, before.y);
    if (!_o.active && front) SetForegroundWindow(front);
    _dragging = false;
  });
}

void App::table() const {
  std::printf("\n%-20s %11s %-12s %5s %5s | %-13s | %-19s | %-15s | %-13s | %-11s | %-31s | %s\n", "", "window", "path",
              "pres.", "strip", "draw ms", "strip->handed ms", "taken->handed", "->expected", "gap ms", "menu frame ms",
              "CPU % of a core");
  std::printf(
      "%-20s %11s %-12s %5s %5s | %6s %6s | %5s %6s %6s | %4s %4s %5s | %6s %6s | %5s %5s | %4s %5s %5s %5s %6s | %5s "
      "%5s %5s %s\n",
      "", "", "", "/s", "/s", "mean", "99%", "50%", "99%", "worst", "top", "bot.", "95%", "top", "bot.", "worst",
      "begin", "/s", "50%", "99%", "hand", "held", "all", "draw", "main", "(machine)");
  for (const Row &r : _rows) {
    const Counts &c = r.c;
    const int n = int(c.present_t.size());
    std::vector<double> gaps;
    for (int i = 1; i < n; i++) gaps.push_back((c.present_t[size_t(i)] - c.present_t[size_t(i) - 1]) * 1e3);
    char way[32], size[24];
    const int known = std::max(c.direct, std::max(c.composited, c.unknown));
    std::snprintf(way, sizeof way, "%s%s",
                  !n                      ? "none"
                  : known == c.direct     ? "direct"
                  : known == c.composited ? "composited"
                                          : "not known",
                  known == n ? "" : "*");
    std::snprintf(size, sizeof size, "%dx%d", r.width, r.height);
    std::printf(
        "%-20s %11s %-12s %5.0f %5.0f | %6.3f %6.3f | %5.2f %6.2f %6.1f | %4.1f %4.1f %5.1f | %6.1f %6.1f | %5.1f "
        "%5.1f | "
        "%4.0f %5.2f %5.2f %5.2f %6.1f | %5.0f %5.1f %5.1f (%.0f)\n",
        r.name.c_str(), size, way, n / r.seconds, c.strips / r.seconds, mean(c.draw_ms), at_part(c.draw_ms, 0.99),
        at_part(c.strip_ms, 0.5), at_part(c.strip_ms, 0.99), most(c.strip_ms), mean(r.top), mean(r.bottom),
        mean(r.slow), mean(r.shown_top), mean(r.shown_bottom), most(gaps), r.first_gap_ms,
        double(c.frame_ms.size()) / r.seconds, at_part(c.frame_ms, 0.5), at_part(c.frame_ms, 0.99),
        at_part(c.hand_ms, 0.5), r.held_ms, r.process * 100, r.render * 100, r.main * 100, r.machine * 100);
    if (known != n || c.skipped || c.lost)
      std::printf("    * direct %d, composited %d, not known %d; skipped %d, lost %d\n", c.direct, c.composited,
                  c.unknown, c.skipped, c.lost);
  }
  for (const Row &r : _rows)
    std::printf(
        "%-20s %.0f Hz, %.2f s; strip -> expected on the screen %.2f ms (99%% %.2f); a present alone %.3f ms (99%% "
        "%.3f), waited for before it "
        "%.3f ms (99%% %.3f, most %.1f); the menu's "
        "image to the GPU, a piece: %.3f ms (most %.2f), %d of them; drawn %.1f windows a second\n",
        r.name.c_str(), r.hz, r.seconds, at_part(r.c.shown_ms, 0.5), at_part(r.c.shown_ms, 0.99),
        at_part(r.c.present_ms, 0.5), at_part(r.c.present_ms, 0.99), at_part(r.c.room_ms, 0.5),
        at_part(r.c.room_ms, 0.99), most(r.c.room_ms), at_part(r.c.ui_ms, 0.5), most(r.c.ui_ms), int(r.c.ui_ms.size()),
        r.c.drawn / r.seconds);
}

}  // namespace

int main(int argc, char **argv) {
  Options o;
  std::vector<std::string> plain;
  for (int i = 1; i < argc; i++) {
    const std::string a = argv[i];
    const char *next = i + 1 < argc ? argv[i + 1] : "";
    if (a == "--hdz")
      o.hdz = true;
    else if (a == "--measure")
      o.measure = true;
    else if (a == "--active")
      o.active = true;
    else if (a == "--drag")
      o.drag = true;
    else if (a == "--seconds")
      o.seconds = std::atof(next), i++;
    else if (a == "--rounds")
      o.rounds = std::max(1, std::atoi(next)), i++;
    else if (a == "--only")
      o.only = next, i++;
    else if (a == "--monitor")
      o.monitor = std::atoi(next), i++;
    else if (a == "--gpu")
      o.gpu = std::atoi(next), i++;
    else if (a == "--shots")
      o.folder = next, i++;
    else if (a == "--check")
      o.check = std::atoi(next), i++;
    else if (a == "--scale")
      o.scale = float(std::atof(next)), i++;
    else if (a == "--size" || a == "--offscreen") {
      o.offscreen |= a == "--offscreen";
      if (std::sscanf(next, "%dx%d", &o.width, &o.height) != 2) return std::printf("%s WxH\n", a.c_str()), 2;
      i++;
    } else if (a.rfind("--", 0) == 0)
      return std::printf("what is %s?\n", a.c_str()), 2;
    else
      plain.push_back(a);
  }
  if (plain.empty())
    return std::printf("desk_slice FILE.cs16 MHZ [--hdz] [--measure] ... (tools/slice.cpp says more)\n"), 2;
  o.file = plain[0];
  if (plain.size() > 1) o.mhz = std::atof(plain[1].c_str());
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  // as platform/ has it for the app, but for the log's file
  timeBeginPeriod(1);
  PROCESS_POWER_THROTTLING_STATE full{
      PROCESS_POWER_THROTTLING_CURRENT_VERSION,
      PROCESS_POWER_THROTTLING_EXECUTION_SPEED | PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION, 0};
  SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &full, sizeof full);
  return App(o).run();
}
