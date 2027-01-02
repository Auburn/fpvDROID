// desk_ui_toolkit_tests: the menu's toolkit (desktop/ui/, all but the pages) (ctest: "ui_toolkit_tests").
//   desk_ui_toolkit_tests                     the tests
//   desk_ui_toolkit_tests gallery <folder>    every control, drawn at 100 % and 200 %, as PNGs to look at
//   desk_ui_toolkit_tests speed               how long a frame takes
#include <SDL3/SDL.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "imgui.h"
#include "ui/dialogs.h"
#include "ui/host.h"
#include "ui/png.h"
#include "ui/raster.h"
#include "ui/sdl_input.h"
#include "ui/widgets.h"

using namespace kp::desk;
namespace skin = kp::desk::skin;

namespace {

int g_failed = 0;
#define CHECK(what, ...)                                     \
  do {                                                       \
    if (!(what)) {                                           \
      g_failed++;                                            \
      std::printf("%s:%d: %s: ", __FILE__, __LINE__, #what); \
      std::printf("" __VA_ARGS__);                           \
      std::printf("\n");                                     \
    }                                                        \
  } while (0)

// The key held down for select all and paste (ImGui takes Cmd for them on a Mac)
#if defined(__APPLE__)
constexpr int kHeld = kSuper;
constexpr SDL_Keymod kHeldSdl = SDL_KMOD_LGUI;
#else
constexpr int kHeld = kCtrl;
constexpr SDL_Keymod kHeldSdl = SDL_KMOD_LCTRL;
#endif

double seconds() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// ------------------------------------------------------------------------------------------------ a menu of everything
// A picture with something in every pixel of it
std::shared_ptr<const kp::Still> speckled() {
  std::mt19937 rng(5);
  kp::Still s(4 * kp::kStillWidth * 180, 255);
  for (size_t i = 0; i < s.size(); i++)
    if (i % 4 != 3) s[i] = static_cast<uint8_t>(rng() & 255);
  return std::make_shared<const kp::Still>(std::move(s));
}

struct Gallery {
  const std::shared_ptr<const kp::Still> still = speckled();
  int system = 0, band = 0, channel = 2, fit = 0, rate = 0, chosen_tab = 0, scale_words = 0;
  bool comb = true, smooth = false, vsync = false, analog_open = true, hdzero_open = false, offset = false;
  float size = 0.85f, gain = 30, spacing = -0.4f;
  int scans = 0, records = 0;
  ui::Slid last;

  void build(float w, float h) {
    using namespace ui;
    const float rail_w = dp(120);
    Surface menu("menu", {0, 0, w, h});
    set_dialog_words("Cancel", "Save");
    const Box all{dp(12), dp(8), w - 2 * dp(12), h - 2 * dp(8)};
    dot(all.x + dp(16), all.y + dp(12), 8, skin::kAccent);
    text({all.x + dp(28), all.y, all.w - dp(120), dp(24)}, "NTSC \xc2\xb7 60 fps \xc2\xb7 27 dB", kDetail,
         skin::kText2);
    text_button("again", {all.right() - dp(80), all.y, dp(80), dp(24)}, "Try again");
    const Box rail{all.x, all.y + dp(30), rail_w, dp(6 * 40 + 16)};
    card(rail);
    const char *tabs[] = {"Channel", "Spectrum", "View", "Picture", "Signal", "DVR"};
    for (int i = 0; i < 6; i++)
      if (rail_tab(tabs[i],
                   {rail.x + dp(8), rail.y + dp(8) + static_cast<float>(i) * dp(40), rail.w - 2 * dp(8), dp(38)},
                   tabs[i], i == chosen_tab))
        chosen_tab = i;
    spaced({rail.x + dp(10), rail.bottom() + dp(12), rail.w, dp(16)}, "fpvDROID", {11, true}, skin::kText3, 0.32f);
    const Box at{rail.right() + dp(10), rail.y, all.right() - rail.right() - dp(10), all.bottom() - rail.y};
    card(at);
    page(at);
  }

  void page(const ui::Box &at) {
    using namespace ui;
    Page p("page", at.in(dp(1)));
    const std::vector<std::string> systems = {"Analog", "HDZero"}, bands = {"R", "F", "A", "B", "E", "L"};
    Box head = p.take(kPickerHeight);
    segmented("system", head.left_part(dp(150)), systems, &system);
    p.gap(10);
    head = p.take(kPickerHeight);
    segmented("band", head.left_part(dp(228)), bands, &band);
    text(head.from(dp(240)), "Raceband", kDetail, skin::kText2);
    p.gap(12);
    const int mhz[] = {5658, 5695, 5732, 5769}, lit[] = {1, 0, 0, 2};
    for (int r = 0; r < 2; r++) {
      const Box line = p.take(64);
      for (int c = 0; c < 2; c++) {
        const int i = r * 2 + c;
        const std::string name = "R" + std::to_string(i + 1);
        if (channel_tile(name, line.column(2, c, dp(8)), name, std::to_string(mhz[i]), lit[i], channel == i, Mark::None,
                         i == 3 ? still : nullptr))
          channel = i;
      }
      p.gap(r ? 14 : 8);
    }
    Flow flow(p, kPillHeight);
    if (pill("scan", flow.next(pill_width("Scan")), "Scan")) scans++;
    tooltip("Looks through all the channels for video");
    for (const char *n : {"R8", "R4", "R1"}) {
      Box b = flow.next(chip_width(n));
      chip(n, b.middle(b.w, dp(kChipHeight)), n, n[1] == '8' ? 3 : n[1] == '4' ? 2 : 1);
    }
    for (const char *n : {"Wi-Fi 149", "Wi-Fi 165"}) {
      Box b = flow.next(chip_width(n, "in use"));
      chip(n, b.middle(b.w, dp(kChipHeight)), n, 0, "in use", skin::kWifi);
    }
    pill("sweeping", flow.next(pill_width("Sweeping")), "Sweeping", false);
    p.gap(12);
    p.line();
    p.choice("Scaling", "The whole picture, as large as fits", 200, {"Fit", "Stretch", "Crop"}, &fit);
    p.line();
    last = p.slider("Size", std::to_string(static_cast<int>(size * 100 + 0.5f)) + "% of what fits", {0.2f, 1.5f, 1},
                    &size);
    p.line();
    p.slider("Eye spacing", "For goggles", {-1, 1, 0, true}, &spacing);
    p.line();
    p.toggle(
        "Vsync",
        "Each picture shown whole. Off, it is drawn in strips as it is decoded, which is quicker by about a frame.",
        &vsync);
    p.line();
    p.toggle("Tune beside the channel", "Only at 40 MS/s", &offset, false);
    p.line();
    if (p.section("Analog", &analog_open)) {
      p.set_in(16);
      p.line();
      p.toggle("Comb filter", "Separates colour from brightness across lines and frames.", &comb);
      p.line();
      p.toggle("Smooth lines", "", &smooth);
      p.set_in(0);
    }
    p.line();
    if (p.section("HDZero", &hdzero_open)) {
      p.set_in(16);
      p.line();
      p.toggle("Show OSD", "The goggles' text over the picture", &smooth);
      p.set_in(0);
    }
    p.line();
    if (p.button("Quality", "Of the recordings", "Balanced \xc2\xb7 20 Mbps"))
      ask_choice("Recording quality", {"Low", "Balanced", "Best", "Custom\xe2\x80\xa6"}, 1, [](int) {});
    p.line();
    p.gap(12);
    p.words("USB 99.8 % \xc2\xb7 40 MS/s \xc2\xb7 gain 30 dB\nLoad 41 % \xc2\xb7 none dropped \xc2\xb7 picture 26 ms");
    p.gap(16);
    const Box foot = p.take(56);
    record_button("rec", foot.left_part(dp(56)), RecordSign::Record);
    record_button("stop", foot.from(dp(48)).left_part(dp(56)), RecordSign::Stop);
    record_button("saving", foot.from(dp(96)).left_part(dp(56)), RecordSign::Saving);
    picture_button("menu", Box{foot.x + dp(160), foot.y, dp(120), foot.h}.middle(dp(110), dp(kPillHeight)), "Menu");
    const Box icons = p.take(36);
    int i = 0;
    for (Icon k : {Icon::FullScreen, Icon::Window, Icon::Close, Icon::Left, Icon::Right, Icon::Down, Icon::Up}) {
      ImGui::PushID(i);
      icon_button("icon", {icons.x + static_cast<float>(i++) * dp(40), icons.y, dp(36), dp(36)}, k,
                  k == Icon::FullScreen);
      ImGui::PopID();
    }
  }
};

// Frames until nothing moves any more, the clock going on by a sixtieth each
struct Driver {
  UiHost host;
  int w, h;
  float scale;
  double t = 100;
  std::function<void()> build;
  UiHost::Frame last;

  Driver(int width, int height, float s, std::function<void()> b)
      : w(width), h(height), scale(s), build(std::move(b)) {}
  const UiHost::Frame &frame(double dt = 1 / 60.) {
    t += dt;
    return host.frame(w, h, scale, t, build);
  }
  int settle(int most = 200) {
    int n = 0;
    do {
      frame();
      n++;
    } while (host.wanted_at() <= t + 1 / 60. && n < most);
    return n;
  }
  void wait(double s) {
    for (const double end = t + s; t < end;) frame();
  }
  void click(float x, float y) {
    host.mouse_moved(x, y);
    host.mouse_button(0, true, x, y);
    frame();
    host.mouse_button(0, false, x, y);
    settle();
  }
  void press(Key k, int mods = 0) {
    host.key(k, true, mods);
    frame();
    host.key(k, false, mods);
    settle();
  }
  bool save(const std::string &path, uint32_t behind = 0) {
    const UiHost::Frame &f = frame();
    const std::vector<uint8_t> px = over_colour(f.rgba, f.width, f.height, f.stride, behind);
    std::printf("%s\n", path.c_str());
    return write_png(path, px.data(), f.width, f.height, static_cast<size_t>(f.width) * 4, 3);
  }
};

// A part of the image, each pixel `by` times as large: to see what the text's edges are like
bool save_large(const UiHost::Frame &f, const RectI &part, int by, const std::string &path) {
  const std::vector<uint8_t> px = over_colour(f.rgba, f.width, f.height, f.stride, 0);
  const int w = part.width() * by, h = part.height() * by;
  std::vector<uint8_t> out(static_cast<size_t>(w) * h * 4);
  for (int y = 0; y < h; y++)
    for (int x = 0; x < w; x++)
      std::memcpy(&out[(static_cast<size_t>(y) * w + x) * 4],
                  &px[(static_cast<size_t>(part.y0 + y / by) * f.width + part.x0 + x / by) * 4], 4);
  std::printf("%s\n", path.c_str());
  return write_png(path, out.data(), w, h, static_cast<size_t>(w) * 4, 3);
}

int gallery(const std::string &folder) {
  std::filesystem::create_directories(folder);
  for (const float scale : {1.f, 1.5f, 2.f}) {
    const std::string at = folder + "/" + (scale == 1 ? "100" : scale == 2 ? "200" : "150") + "_";
    Gallery g;
    const int w = static_cast<int>(560 * scale), h = static_cast<int>(1240 * scale);
    Driver d(w, h, scale, [&] { g.build(static_cast<float>(w), static_cast<float>(h)); });
    d.settle();
    bool ok = d.save(at + "all.png");
    if (scale == 1) {
      ok &= save_large(d.frame(), {145, 40, 375, 240}, 4, at + "all_4x.png");
      ok &= save_large(d.frame(), {145, 760, 375, 960}, 4, at + "rows_4x.png");
    }
    // the pointer on the Scan button, and its tooltip under it
    d.host.mouse_moved(200 * scale, 311 * scale);
    d.wait(0.8);
    ok &= d.save(at + "tooltip.png");
    d.host.mouse_left();
    for (int i = 0; i < 9; i++) d.press(Key::Tab);
    ok &= d.save(at + "keyboard.png");
    d.host.leave_keyboard();
    ui::notice("Saved fpvDROID/clip 2026-12-25 14.03.12.mp4");
    ui::notice("The oldest clip was deleted, to keep the recordings within 20 GB");
    ui::ask_choice("Recording quality",
                   {"Low \xc2\xb7 NTSC 8 Mbps", "Balanced \xc2\xb7 NTSC 20 Mbps", "Best \xc2\xb7 NTSC 40 Mbps",
                    "Custom\xe2\x80\xa6"},
                   1, [](int) {});
    d.wait(0.5);
    ok &= d.save(at + "choice.png");
    d.host.close_dialog();
    d.wait(6);
    ui::ask_number({"Custom bitrate", "Mbps", "20", true,
                    [](const std::string &) { return std::string("Not a number from 1 to 200"); }, "Use Balanced",
                    [] {}});
    d.wait(0.3);
    d.press(Key::Enter);
    ok &= d.save(at + "number.png");
    d.host.close_dialog();
    d.settle();
    ui::ask_confirm(
        "Delete the oldest clips?", "The clips take up 31 GB. To keep them within 20 GB, the oldest are deleted now.",
        "Delete", [] {}, true);
    d.wait(0.3);
    ok &= d.save(at + "confirm.png");
    // over the picture: a bright one with stripes, the worst there is to read on
    const int pw = static_cast<int>(640 * scale), ph = static_cast<int>(200 * scale);
    std::vector<uint8_t> picture(static_cast<size_t>(pw) * ph * 4, 255);
    for (int y = 0; y < ph; y++)
      for (int x = 0; x < pw; x++)
        for (int c = 0; c < 3; c++)
          picture[(static_cast<size_t>(y) * pw + x) * 4 + c] =
              static_cast<uint8_t>((static_cast<int>((x + y) / (16 * scale)) % 2 ? 235 : 170) - x * (c + 1) * 25 / pw);
    Driver over(pw, ph, scale, [&] {
      using namespace ui;
      Surface all("over", {0, 0, static_cast<float>(pw), static_cast<float>(ph)});
      dot(dp(24), dp(28), 8, skin::kWarn);
      text_over_picture({dp(36), dp(16), dp(400), dp(24)}, "The adapter was unplugged. Plug it in again.", kDetail,
                        skin::kText);
      text_over_picture({dp(16), dp(50), dp(200), dp(30)}, "R8", {22, true}, skin::white(255));
      text_over_picture({dp(16), dp(80), dp(300), dp(20)}, "5917 MHz \xc2\xb7 A 27 dB \xc2\xb7 B 24 dB", kPicker,
                        skin::kText);
      record_button("rec", {dp(500), dp(16), dp(56), dp(56)}, RecordSign::Record);
      record_button("stop", {dp(560), dp(16), dp(56), dp(56)}, RecordSign::Stop);
      record_button("saving", {dp(500), dp(80), dp(56), dp(56)}, RecordSign::Saving);
      icon_button("full", {dp(570), dp(90), dp(36), dp(36)}, Icon::FullScreen, true);
      picture_button("menu", {dp(16), dp(130), picture_button_width("Menu"), dp(kPillHeight)}, "Menu");
      picture_button("saving2", {dp(140), dp(130), picture_button_width("Recording"), dp(kPillHeight)}, "Recording",
                     false);
    });
    over.settle();
    const UiHost::Frame &f = over.frame();
    const std::vector<uint8_t> px = over_picture(f.rgba, pw, ph, f.stride, picture.data(), static_cast<size_t>(pw) * 4);
    ok &= write_png(at + "over_picture.png", px.data(), pw, ph, static_cast<size_t>(pw) * 4, 3);
    if (!ok) return 1;
  }
  return 0;
}

// ------------------------------------------------------------------------------------------------ the rasteriser
// The same drawn slowly and plainly: every pixel of every triangle asked whether its middle is inside, all sums in double.
std::vector<uint32_t> drawn_plainly(const ImDrawData &data, int w, int h) {
  std::vector<uint32_t> px(static_cast<size_t>(w) * h, 0);
  const auto snap = [](float v) { return static_cast<int64_t>(std::floor(v * 256 + 0.5f)); };
  for (const ImDrawList *list : data.CmdLists) {
    for (const ImDrawCmd &cmd : list->CmdBuffer) {
      const ImTextureData *tex = cmd.TexRef._TexData;
      const auto texel = [&](int x, int y, int c) -> double {
        x = std::clamp(x, 0, tex->Width - 1);
        y = std::clamp(y, 0, tex->Height - 1);
        const uint8_t *p = tex->Pixels + (static_cast<size_t>(y) * tex->Width + x) * tex->BytesPerPixel;
        return tex->BytesPerPixel == 4 ? p[c] / 255. : c == 3 ? *p / 255. : 1;
      };
      const int cx0 = std::max(static_cast<int>(cmd.ClipRect.x), 0),
                cy0 = std::max(static_cast<int>(cmd.ClipRect.y), 0);
      const int cx1 = std::min(static_cast<int>(cmd.ClipRect.z), w),
                cy1 = std::min(static_cast<int>(cmd.ClipRect.w), h);
      for (unsigned i = 0; i + 3 <= cmd.ElemCount; i += 3) {
        const ImDrawVert *v[3];
        int64_t x[3], y[3];
        for (int k = 0; k < 3; k++)
          v[k] = &list->VtxBuffer[static_cast<int>(cmd.VtxOffset +
                                                   list->IdxBuffer[static_cast<int>(cmd.IdxOffset + i) + k])];
        for (int k = 0; k < 3; k++) x[k] = snap(v[k]->pos.x), y[k] = snap(v[k]->pos.y);
        int64_t area = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]);
        if (area == 0) continue;
        if (area < 0) std::swap(v[1], v[2]), std::swap(x[1], x[2]), std::swap(y[1], y[2]), area = -area;
        const int x0 = std::max<int>(cx0, static_cast<int>(*std::min_element(x, x + 3) / 256) - 1),
                  x1 = std::min<int>(cx1, static_cast<int>(*std::max_element(x, x + 3) / 256) + 2);
        const int y0 = std::max<int>(cy0, static_cast<int>(*std::min_element(y, y + 3) / 256) - 1),
                  y1 = std::min<int>(cy1, static_cast<int>(*std::max_element(y, y + 3) / 256) + 2);
        for (int py = y0; py < y1; py++) {
          for (int qx = x0; qx < x1; qx++) {
            const int64_t mx = qx * 256 + 128, my = py * 256 + 128;
            double part[3];
            bool in = true;
            for (int k = 0; k < 3 && in; k++) {  // the edge across from corner k; y goes down, so a left edge goes up
              const int a = (k + 1) % 3, b = (k + 2) % 3;
              const int64_t e = (x[b] - x[a]) * (my - y[a]) - (y[b] - y[a]) * (mx - x[a]);
              const bool top_left = y[b] < y[a] || (y[b] == y[a] && x[b] > x[a]);
              in = e > 0 || (e == 0 && top_left);
              part[k] = static_cast<double>(e) / static_cast<double>(area);
            }
            if (!in) continue;
            const double tu = (part[0] * v[0]->uv.x + part[1] * v[1]->uv.x + part[2] * v[2]->uv.x) * tex->Width - 0.5;
            const double tv = (part[0] * v[0]->uv.y + part[1] * v[1]->uv.y + part[2] * v[2]->uv.y) * tex->Height - 0.5;
            const double fu = tu - std::floor(tu), fv = tv - std::floor(tv);
            const int iu = static_cast<int>(std::floor(tu)), iv = static_cast<int>(std::floor(tv));
            double src[4];
            for (int c = 0; c < 4; c++) {
              const double t = (texel(iu, iv, c) * (1 - fu) + texel(iu + 1, iv, c) * fu) * (1 - fv) +
                               (texel(iu, iv + 1, c) * (1 - fu) + texel(iu + 1, iv + 1, c) * fu) * fv;
              double col = 0;
              for (int k = 0; k < 3; k++) col += part[k] * (v[k]->col >> (8 * c) & 255);
              src[c] = t * col / 255;
            }
            uint32_t &d = px[static_cast<size_t>(py) * w + qx], out = 0;
            for (int c = 0; c < 4; c++) {
              const double add = c == 3 ? src[3] : src[c] * src[3];
              out |= static_cast<uint32_t>(std::floor((add + (d >> (8 * c) & 255) / 255. * (1 - src[3])) * 255 + 0.5))
                     << (8 * c);
            }
            d = out;
          }
        }
      }
    }
  }
  return px;
}

struct Apart {
  int most = 0;  // the largest difference of any channel
  int over_one = 0;  // pixels with one of more than 1
  int x = 0, y = 0;
};
Apart apart(const uint8_t *a, const std::vector<uint32_t> &b, int w, int h) {
  Apart r;
  const uint8_t *q = reinterpret_cast<const uint8_t *>(b.data());
  for (int i = 0; i < w * h; i++) {
    int most = 0;
    for (int c = 0; c < 4; c++) most = std::max(most, std::abs(a[i * 4 + c] - q[i * 4 + c]));
    if (most > r.most) r.most = most, r.x = i % w, r.y = i / w;
    r.over_one += most > 1;
  }
  return r;
}

uint32_t pixel(const UiHost::Frame &f, int x, int y) {
  uint32_t v;
  std::memcpy(&v, f.rgba + static_cast<size_t>(y) * f.stride + static_cast<size_t>(x) * 4, 4);
  return v;
}

void test_simple_shapes() {
  std::function<void(ImDrawList *)> what;
  Driver d(64, 48, 1, [&] { what(ImGui::GetBackgroundDrawList()); });
  // exactly the pixels between x 10..14 and y 20..23, and nothing of any other
  what = [](ImDrawList *l) { l->AddRectFilled({10, 20}, {14, 23}, IM_COL32(255, 0, 0, 255)); };
  const UiHost::Frame *f = &d.frame();
  int wrong = 0;
  for (int y = 0; y < 48; y++)
    for (int x = 0; x < 64; x++)
      wrong += pixel(*f, x, y) != (x >= 10 && x < 14 && y >= 20 && y < 23 ? 0xff0000ffu : 0u);
  CHECK(wrong == 0, "%d pixels", wrong);
  // half clear: multiplied by its alpha on nothing, and laid over a colour
  what = [](ImDrawList *l) {
    l->AddRectFilled({0, 0}, {8, 8}, IM_COL32(200, 100, 50, 255));
    l->AddRectFilled({4, 0}, {12, 8}, IM_COL32(255, 0, 255, 128));
  };
  f = &d.frame();
  CHECK(pixel(*f, 2, 2) == 0xff3264c8u, "%08x", pixel(*f, 2, 2));
  CHECK(pixel(*f, 10, 2) == 0x80800080u, "%08x", pixel(*f, 10, 2));
  CHECK(pixel(*f, 6, 2) == 0xff9932e4u, "%08x",
        pixel(*f, 6, 2));  // 200 * 127/255 + 128, 100 * 127/255, 50 * 127/255 + 128
  // a middle right on an edge is the shape's whose left or top edge it is: two boxes that meet at half pixels
  what = [](ImDrawList *l) {
    l->PushDrawFlag(ImDrawFlags_AAFill, false);
    l->AddQuadFilled({4.5f, 4.5f}, {8.5f, 4.5f}, {8.5f, 8.5f}, {4.5f, 8.5f}, IM_COL32(255, 255, 255, 128));
    l->AddQuadFilled({8.5f, 4.5f}, {12.5f, 4.5f}, {12.5f, 8.5f}, {8.5f, 8.5f}, IM_COL32(255, 255, 255, 128));
    l->PopDrawFlag();
  };
  f = &d.frame();
  wrong = 0;
  for (int y = 0; y < 48; y++)
    for (int x = 0; x < 64; x++) wrong += pixel(*f, x, y) != (x >= 4 && x < 12 && y >= 4 && y < 8 ? 0x80808080u : 0u);
  CHECK(wrong == 0, "%d pixels", wrong);
  // the clip rectangle, to the pixel
  what = [](ImDrawList *l) {
    l->PushClipRect({5, 6}, {9, 10});
    l->AddCircleFilled({7, 8}, 20, IM_COL32_WHITE);
    l->PopClipRect();
  };
  f = &d.frame();
  wrong = 0;
  for (int y = 0; y < 48; y++)
    for (int x = 0; x < 64; x++) wrong += pixel(*f, x, y) != (x >= 5 && x < 9 && y >= 6 && y < 10 ? 0xffffffffu : 0u);
  CHECK(wrong == 0, "%d pixels", wrong);
}

// Shapes of every kind ImGui draws, anywhere, partly outside
struct Scene {
  struct Shape {
    int kind;
    float x, y, w, h, round;
    uint32_t col, col2;
    std::string words;
    bool clipped;
  };
  std::vector<Shape> shapes;
  std::mt19937 rng;
  int w, h;
  Scene(uint32_t seed, int width, int height) : rng(seed), w(width), h(height) {}
  float in(float a, float b) { return a + (b - a) * static_cast<float>(rng() & 0xffff) / 65536.f; }
  Shape any() {
    static const char *const kWords[] = {
        "R8", "5917", "Channel", "NTSC \xc2\xb7 60 fps", "Comb filter\xe2\x80\xa6", "gjpqy", "\xe2\x88\x92 12 dB"};
    const bool whole = rng() % 2;
    const auto place = [&](float v) { return whole ? std::round(v) : v; };
    return {static_cast<int>(rng() % 10),
            place(in(-20, static_cast<float>(w))),
            place(in(-20, static_cast<float>(h))),
            place(in(1, 90)),
            place(in(1, 60)),
            place(in(0, 24)),
            static_cast<uint32_t>(rng()) | (rng() % 3 ? 0 : 0xff000000u),
            static_cast<uint32_t>(rng()),
            kWords[rng() % 7],
            rng() % 4 == 0};
  }
  void draw(ImDrawList *l) const {
    for (const Shape &s : shapes) {
      const ImVec2 a(s.x, s.y), b(s.x + s.w, s.y + s.h);
      if (s.clipped) l->PushClipRect({s.x + s.w / 4, s.y}, {s.x + s.w, s.y + s.h * 0.7f}, true);
      switch (s.kind) {
        case 0: l->AddRectFilled(a, b, s.col); break;
        case 1: l->AddRectFilled(a, b, s.col, s.round); break;
        case 2: l->AddRect(a, b, s.col, s.round, 1 + s.round / 10); break;
        case 3: l->AddCircleFilled(a, s.h / 2, s.col); break;
        case 4: l->AddCircle(a, s.h / 2, s.col, 0, 1 + s.round / 8); break;
        case 5: l->AddRectFilledMultiColor(a, b, s.col, s.col, s.col2, s.col2); break;
        case 6: l->AddRectFilledMultiColor(a, b, s.col, s.col2, s.col, s.col2); break;
        case 7: {
          ImVec2 p[8];
          for (int i = 0; i < 8; i++)
            p[i] = {s.x + s.w * static_cast<float>(i) / 7,
                    s.y + s.h * static_cast<float>((i * 5 + static_cast<int>(s.col & 7)) % 8) / 7};
          l->AddPolyline(p, 8, s.col, 1 + s.round / 6);
          break;
        }
        case 8: {
          const ImVec2 p[5] = {{s.x, s.y},
                               {s.x + s.w, s.y + s.h / 4},
                               {s.x + s.w / 2, s.y + s.h / 2},
                               {s.x + s.w, s.y + s.h},
                               {s.x, s.y + s.h}};
          l->AddConcavePolyFilled(p, 5, s.col);
          break;
        }
        default: l->AddText(nullptr, 10 + s.round, a, s.col, s.words.c_str()); break;
      }
      if (s.clipped) l->PopClipRect();
    }
  }
};

void test_against_plain() {
  int worst = 0, over_one = 0;
  for (uint32_t seed = 1; seed <= 150; seed++) {
    Scene scene(seed, 200, 150);
    // (each shape over another is rounded to whole steps anew: many of them, one on the other, may add up to more)
    const int shapes = seed % 2 ? 12 : 1, allowed = seed % 2 ? 4 : 1;
    if (shapes == 1) scene.shapes.push_back({0, 0, 0, 200, 150, 0, 0xffa06030u, 0, "", false});
    for (int i = 0; i < shapes; i++) scene.shapes.push_back(scene.any());
    Driver d(scene.w, scene.h, 1, [&] { scene.draw(ImGui::GetBackgroundDrawList()); });
    const UiHost::Frame &f = d.frame();
    const Apart r = apart(f.rgba, drawn_plainly(*ImGui::GetDrawData(), scene.w, scene.h), scene.w, scene.h);
    CHECK(r.most <= allowed, "scene %u: %d apart at %d, %d", seed, r.most, r.x, r.y);
    worst = std::max(worst, r.most);
    over_one += r.over_one;
    int bright = 0;  // a colour brighter than its alpha would light up whatever is under it
    for (int i = 0; i < scene.w * scene.h; i++)
      for (int c = 0; c < 3; c++) bright += f.rgba[i * 4 + c] > f.rgba[i * 4 + 3];
    CHECK(bright == 0, "scene %u: %d", seed, bright);
  }
  std::printf("150 scenes against the plain rasteriser: %d of 255 apart at most, %d of %d pixels more than 1\n", worst,
              over_one, 150 * 200 * 150);
  for (const float scale : {1.f, 1.25f, 2.f}) {
    Gallery g;
    const int w = static_cast<int>(560 * scale), h = static_cast<int>(1000 * scale);
    Driver d(w, h, scale, [&] { g.build(static_cast<float>(w), static_cast<float>(h)); });
    d.settle();
    d.host.redraw_all();
    const UiHost::Frame &f = d.frame();
    const Apart r = apart(f.rgba, drawn_plainly(*ImGui::GetDrawData(), w, h), w, h);
    std::printf("the whole menu at %.0f %%: %d apart at most, %d of %d pixels more than 1\n", scale * 100, r.most,
                r.over_one, w * h);
    CHECK(r.most <= 3, "at %d, %d", r.x, r.y);
  }
}

// After a frame: the image is what drawing all of it anew gives, and all that is not as `before` had it was handed on.
void check_whole(const UiHost::Frame &f, const std::vector<uint8_t> &before, const char *what, int n) {
  Raster whole;
  whole.draw(*ImGui::GetDrawData(), f.width, f.height);
  const size_t bytes = f.stride * static_cast<size_t>(f.height);
  CHECK(std::memcmp(whole.pixels(), f.rgba, bytes) == 0, "%s %d: not what a whole redraw gives", what, n);
  if (before.size() != bytes) return;
  int missed = 0;
  for (int y = 0; y < f.height; y++) {
    for (int x = 0; x < f.width; x++) {
      const size_t i = static_cast<size_t>(y) * f.stride + static_cast<size_t>(x) * 4;
      if (std::memcmp(&before[i], f.rgba + i, 4) == 0) continue;
      bool told = false;
      for (const RectI &r : f.changed) told |= x >= r.x0 && x < r.x1 && y >= r.y0 && y < r.y1;
      missed += !told;
    }
  }
  CHECK(missed == 0, "%s %d: %d changed pixels not handed on", what, n, missed);
}
std::vector<uint8_t> copy(const UiHost::Frame &f) {
  return {f.rgba, f.rgba + f.stride * static_cast<size_t>(f.height)};
}

void test_changes() {
  for (uint32_t seed = 1; seed <= 12; seed++) {
    Scene scene(seed * 77, 420, 300);
    for (int i = 0; i < 25; i++) scene.shapes.push_back(scene.any());
    Driver d(scene.w, scene.h, 1, [&] { scene.draw(ImGui::GetBackgroundDrawList()); });
    d.frame();
    for (int n = 0; n < 40; n++) {
      const std::vector<uint8_t> before = copy(d.frame());
      CHECK(d.frame().changed.empty(), "nothing had changed");
      Scene::Shape &s = scene.shapes[scene.rng() % scene.shapes.size()];
      switch (scene.rng() % 8) {
        case 0: s.x += 1; break;
        case 1: s.col ^= 0x00010000; break;
        case 2: s = scene.any(); break;
        case 3:
          std::swap(s, scene.shapes[scene.rng() % scene.shapes.size()]);
          break;  // the same shapes in another order
        case 4: s.round = scene.in(0, 40); break;  // (a size of text not seen before)
        case 5:
          scene.shapes.erase(scene.shapes.begin());
          scene.shapes.push_back(scene.any());
          break;
        case 6: s.clipped = !s.clipped; break;
        default: s.words += static_cast<char>('!' + scene.rng() % 90); break;
      }
      check_whole(d.frame(), before, "edit", n);
    }
    // the glyphs are packed anew: the same words from other places in the texture
    std::vector<uint8_t> before = copy(d.frame());
    ImGui::GetIO().Fonts->CompactCache();
    check_whole(d.frame(), before, "packed", 0);
  }
  // a glyph made anew in the place of another: the same triangles, and another picture
  Driver d(200, 60, 1, [] { ImGui::GetBackgroundDrawList()->AddText(nullptr, 20, {10, 10}, IM_COL32_WHITE, "R"); });
  d.settle();
  const std::vector<uint8_t> before = copy(d.frame());
  const ImDrawList *l = ImGui::GetDrawData()->CmdLists[0];
  ImTextureData *tex = l->CmdBuffer[0].TexRef._TexData;
  ImTextureRect r{};
  r.x = static_cast<unsigned short>(l->VtxBuffer[0].uv.x * static_cast<float>(tex->Width));
  r.y = static_cast<unsigned short>(l->VtxBuffer[0].uv.y * static_cast<float>(tex->Height));
  r.w = r.h = 8;
  for (int y = 0; y < 8; y++) std::memset(tex->Pixels + (r.y + y) * tex->Width + r.x, 255, 8);
  tex->Updates.push_back(r);
  tex->SetStatus(ImTextureStatus_WantUpdates);
  const UiHost::Frame &f = d.frame();
  CHECK(!f.changed.empty());
  check_whole(f, before, "glyph", 0);
}

void test_menu_changes() {
  Gallery g;
  Driver d(560, 1000, 1, [&] { g.build(560, 1000); });
  const int first = d.settle();
  CHECK(first < 60, "the menu never comes to rest: %d frames", first);
  CHECK(d.host.wanted_at() > d.t + 1e6, "and asks for no frame once it has");
  CHECK(d.frame().changed.empty());
  // a switch: its own place is handed on, not the page
  d.host.mouse_moved(502, 800);
  d.settle();
  std::vector<uint8_t> before = copy(d.frame());
  d.host.mouse_button(0, true, 502, 800);
  d.frame();
  d.host.mouse_button(0, false, 502, 800);
  int area = 0, frames = 0;
  do {
    const UiHost::Frame &f = d.frame();
    check_whole(f, before, "switch", frames);
    before = copy(f);
    int now = 0;
    for (const RectI &r : f.changed) now += r.width() * r.height();
    area = std::max(area, now);
    frames++;
  } while (d.host.wanted_at() <= d.t + 1 / 60. && frames < 100);
  CHECK(g.vsync, "the switch under the pointer is Vsync's");
  CHECK(area > 0 && area < 560 * 1000 / 30, "%d pixels", area);
  CHECK(frames > 5 && frames < 30, "%d frames for its 160 ms", frames);
}

// ------------------------------------------------------------------------------------------------ input
void test_routing() {
  int clicks = 0;
  Driver d(800, 400, 1, [&] {
    ui::Surface menu("menu", {0, 0, 200, 400});
    if (ui::pill("one", {20, 20, 120, 40}, "One")) clicks++;
    if (ui::pill("two", {20, 80, 120, 40}, "Two")) clicks += 100;
  });
  d.settle();
  UiHost &h = d.host;
  // the picture's: nothing is taken, and the menu is not even woken
  CHECK(!h.mouse_moved(500, 200));
  CHECK(!h.wheel(0, 1));
  CHECK(!h.mouse_button(0, true, 500, 200) && !h.mouse_button(0, false, 500, 200));
  CHECK(h.wanted_at() > d.t + 1e6, "the mouse over the picture is no business of the menu's");
  // the menu's
  CHECK(h.mouse_moved(60, 40));
  CHECK(h.wheel(0, 1));
  d.click(60, 40);
  CHECK(clicks == 1, "%d", clicks);
  // down on the picture, up on a button: the picture's to the end, and no click
  CHECK(!h.mouse_button(0, true, 500, 200));
  CHECK(!h.mouse_moved(60, 40));
  d.settle();
  CHECK(!h.mouse_button(0, false, 60, 40));
  d.settle();
  CHECK(clicks == 1, "%d", clicks);
  // down on a button, up over the picture: the menu's to the end, and no click either
  CHECK(h.mouse_button(0, true, 60, 40));
  d.settle(3);
  CHECK(h.mouse_moved(500, 200));
  d.settle(3);
  CHECK(h.mouse_button(0, false, 500, 200));
  d.settle();
  CHECK(clicks == 1, "%d", clicks);
  CHECK(!h.mouse_moved(501, 200), "and then the picture has it again");
  // press and release in one go, between two frames
  h.mouse_button(0, true, 60, 100);
  h.mouse_button(0, false, 60, 100);
  d.settle();
  CHECK(clicks == 101, "%d", clicks);
  // the window loses the keyboard with the button down: no click comes of it, and nothing stays held
  h.mouse_button(0, true, 60, 40);
  d.settle(3);
  h.focus(false);
  h.mouse_moved(500, 200);
  d.settle();
  h.focus(true);
  CHECK(!h.mouse_moved(501, 201), "nothing is held any more");
  d.settle();

  // keys: the app's, until Tab shows where the keyboard is in the menu
  const int before = clicks;
  CHECK(!h.key(Key::Left, true, 0) && !h.key(Key::Space, true, 0) && !h.key(Key::Escape, true, 0) &&
        !h.key(Key::Other, true, 0));
  CHECK(!h.text("r"));
  h.leave_keyboard();
  d.settle();
  CHECK(h.key(Key::Tab, true, 0));
  d.frame();
  CHECK(h.key(Key::Tab, false, 0));
  d.settle();
  CHECK(h.key(Key::Down, true, 0) && h.key(Key::Down, false, 0));
  d.settle();
  CHECK(!h.key(Key::Left, true, kCtrl), "a shortcut stays the app's");
  CHECK(!h.key(Key::Other, true, 0) && !h.text("r"), "and so do letters");
  d.press(Key::Space);
  CHECK(clicks != before, "Space works the button that has the keyboard");
  d.press(Key::Escape);
  CHECK(!h.key(Key::Escape, true, 0) && !h.key(Key::Left, true, 0),
        "Escape leaves the menu, and the next is the app's");
}

// ------------------------------------------------------------------------------------------------ the controls
void test_toggle_and_picker() {
  bool on = false, dead = false;
  int chosen = 0, told = 0;
  Driver d(500, 400, 1, [&] {
    ui::Surface menu("menu", {0, 0, 500, 400});
    ui::Page p("page", {0, 0, 500, 400});
    p.toggle("Switch", "what it does", &on);
    p.toggle("Dead", "", &dead, false);
    if (p.choice("Pick", "", 210, {"A", "B", "C"}, &chosen)) told++;
  });
  d.settle();
  d.click(60, 40);  // (on the words: the whole row works it)
  CHECK(on);
  d.click(455, 44);
  CHECK(!on);
  d.click(60, 100);
  CHECK(!dead, "greyed, it does nothing");
  // the picker is at 268..478, its three choices 68 wide
  const float y = 16 + 56 + 56 + 28;
  d.click(440, y);
  CHECK(chosen == 2 && told == 1, "%d %d", chosen, told);
  d.click(440, y);
  CHECK(told == 1, "the same again is no change");
  d.host.mouse_button(0, true, 300, y);  // down on A, up on B: neither
  d.settle(3);
  d.host.mouse_button(0, false, 370, y);
  d.settle();
  CHECK(chosen == 2, "%d", chosen);
  // the keyboard: the switch, past the dead one, the picker
  d.host.leave_keyboard();
  d.settle();
  for (int i = 0; i < 6 && !on; i++) d.press(Key::Tab), d.press(Key::Space);
  CHECK(on);
  d.press(Key::Tab);
  chosen = 2;  // (it may have been on the way)
  d.press(Key::Left);
  CHECK(chosen == 1, "%d", chosen);
  d.press(Key::Left);
  d.press(Key::Left);
  CHECK(chosen == 0, "%d: it stops at the end", chosen);
  d.press(Key::Right);
  CHECK(chosen == 1);
  d.press(Key::Space);
  d.press(Key::Space);
  CHECK(chosen == 0, "%d: Space goes on and round", chosen);
  CHECK(on && !dead);
  d.press(Key::Tab, kShift);
  d.press(Key::Enter);
  CHECK(!on, "Shift and Tab go back");
}

void test_slider() {
  float v = 0.5f;
  int changes = 0, dones = 0;
  Driver d(500, 300, 1, [&] {
    ui::Surface menu("menu", {0, 0, 500, 300});
    ui::Page p("page", {0, 0, 500, 300});
    p.gap(60);
    const ui::Slid s = ui::slider("value", p.take(36).left_part(218), {0, 2, 1, false, 0.1f}, &v);
    changes += s.changed;
    dones += s.done;
    p.gap(900);
  });
  d.settle();
  // its track runs from 22 + 9 on, 200 px for 0..2; the page begins at 16
  const float y = 16 + 60 + 18;
  const auto x = [](float value) { return 31 + value * 100; };
  UiHost &h = d.host;
  h.mouse_button(0, true, x(0.5f), y);
  d.settle(3);
  h.mouse_moved(x(1.5f), y);
  d.settle(3);
  CHECK(std::fabs(v - 1.5f) < 0.011f, "%f", v);
  CHECK(dones == 0);
  h.mouse_moved(x(1.02f), y + 200);  // near its standard it catches; and it follows the pointer off its place
  d.settle(3);
  CHECK(v == 1, "%f", v);
  h.mouse_moved(700, y);
  d.settle(3);
  CHECK(v == 2, "%f", v);
  h.mouse_button(0, false, 700, y);
  d.settle();
  d.wait(1);
  CHECK(dones == 1 && changes == 3, "%d, %d", dones, changes);
  // a click sets it, and counts as let go once it can be no double click any more
  d.click(x(0.3f), y);
  CHECK(std::fabs(v - 0.3f) < 0.011f && dones == 1, "%f %d", v, dones);
  d.wait(0.6);
  CHECK(dones == 2, "%d", dones);
  // two clicks put the standard back, and that is told once
  d.click(x(1.7f), y);
  d.click(x(1.7f), y);
  CHECK(v == 1, "%f", v);
  d.wait(1);
  CHECK(dones == 3 && v == 1, "%d %f", dones, v);

  // the wheel: a page being scrolled does not turn it, however long the pointer rests on it; pressed, it does, until the
  // pointer has left it
  h.mouse_moved(300, 250);
  d.wait(0.5);
  h.wheel(0, -0.5f);
  d.settle();
  const float moved = 36;  // half a notch
  h.mouse_moved(x(1), y - moved);
  h.wheel(0, 0.5f);
  d.settle();
  CHECK(v == 1, "%f: the page scrolled", v);
  h.mouse_moved(x(1), y);
  d.wait(1);
  h.wheel(0, 1);
  d.settle();
  CHECK(v == 1 && dones == 3, "%f %d", v, dones);
  d.click(x(1), y);
  h.wheel(0, 1);
  h.wheel(0, 1);
  d.settle();
  CHECK(std::fabs(v - 1.2f) < 1e-4f, "%f", v);
  d.wait(1);
  CHECK(dones == 4, "%d: the wheel's steps end as one", dones);
  h.mouse_moved(x(1), y + 100);
  d.settle();
  h.mouse_moved(x(1), y);
  d.wait(1);
  h.wheel(0, 1);
  d.settle();
  CHECK(std::fabs(v - 1.2f) < 1e-4f && dones == 4, "%f %d", v, dones);
  // the keys
  h.leave_keyboard();
  d.settle();
  for (int i = 0; i < 3 && !ImGui::GetIO().NavVisible; i++) d.press(Key::Tab);
  d.press(Key::Right);
  CHECK(std::fabs(v - 1.3f) < 1e-4f, "%f", v);
  d.press(Key::Left);
  d.press(Key::Left);
  CHECK(std::fabs(v - 1.1f) < 1e-4f, "%f", v);
  d.press(Key::End);
  CHECK(v == 2);
  d.wait(1);
  CHECK(dones == 5, "%d", dones);
  // one in whole steps; held still, it says nothing more
  float gain = 30;
  int said = 0;
  Driver e(500, 100, 1, [&] {
    ui::Surface menu("menu", {0, 0, 500, 100});
    said += ui::slider("gain", {0, 20, 468, 36}, {0, 45, 30, false, 1, 1}, &gain).changed;
  });
  e.settle();
  e.host.mouse_button(0, true, 9 + 12.3f * 10, 38);
  e.wait(0.5);
  CHECK(gain == 12 && said == 1, "%f, %d", gain, said);
}

void test_page() {
  bool open = false, seen[30] = {};
  float heading = 0, last = 0;
  Driver d(400, 300, 1, [&] {
    ui::Surface menu("menu", {0, 0, 400, 300});
    ui::Page p("page", {0, 0, 400, 300});
    for (int i = 0; i < 4; i++) p.toggle("Row " + std::to_string(i), "", &seen[i]);
    heading = p.y();
    if (p.section("More", &open))
      for (int i = 4; i < 12; i++) p.toggle("Row " + std::to_string(i), "", &seen[i]);
    last = p.y();
  });
  d.settle();
  const float top = heading;
  d.host.mouse_moved(100, 100);
  d.host.wheel(0, -1);
  d.settle();
  CHECK(heading < top - 5, "it scrolls: %f", heading);
  const float foot = heading;
  d.host.wheel(0, -5);
  d.settle();
  CHECK(heading == foot && std::fabs(last + 16 - 300) < 1.5f, "and stops at its foot: %f %f", heading, last);
  d.host.wheel(0, 20);
  d.settle();
  CHECK(heading == top, "%f", heading);
  d.click(100, top + 28);
  CHECK(open);
  d.settle();
  CHECK(heading >= 0 && heading < 20, "what appears is brought into view, its heading still there: %f", heading);
  d.click(100, heading + 28);
  CHECK(!open);
  d.settle();
  CHECK(std::fabs(last + 16 - 300) < 1.5f, "with less on it, the page is not left scrolled past its end: %f", last);
  // the keyboard goes to a control out of sight: the page follows
  open = true;
  d.host.wheel(0, 20);
  d.settle();
  for (int i = 0; i < 9; i++) d.press(Key::Tab);  // (the first only shows where it is: on the heading that was clicked)
  d.press(Key::Space);
  CHECK(seen[11], "the last row is reached");
  CHECK(last < 320, "and to be seen: %f", last);
  // the handle at the right
  d.host.wheel(0, 50);
  d.settle();
  const float before = heading;
  d.host.mouse_button(0, true, 392, 40);
  d.settle(3);
  d.host.mouse_moved(392, 290);
  d.settle(5);
  d.host.mouse_button(0, false, 392, 290);
  d.settle();
  CHECK(heading < before - 100, "%f, from %f", heading, before);
}

void test_rows_that_appear() {
  bool automatic = true, other = false;
  float gain = 30, below = 0, above = 0, width = 440;
  int dones = 0;
  Driver d(700, 200, 1, [&] {
    ui::Surface menu("menu", {0, 0, width, 200});
    {
      ui::Page p("page", {0, 0, width - 10, 200});
      p.toggle("One", "", &other);
      p.toggle("Two", "", &other);
      above = p.y();
      p.toggle("Automatic", "", &automatic);
      if (p.shows("gain", !automatic)) p.slider("Gain", "30 dB", {0, 45, 30}, &gain);
      below = p.y();
      for (int i = 0; i < 6; i++) p.toggle("After " + std::to_string(i), "", &other);
    }
    const ui::Slid s = ui::edge("edge", {width - 8, 0, 8, 200}, &width, 380, 640);
    dones += s.done;
  });
  d.settle();
  const float top = above;
  d.click(100, above + 28);
  CHECK(!automatic);
  CHECK(above < top && above >= 0 && below <= 200, "the row that came is brought into view, no further: %f..%f", above,
        below);
  const float held = above;
  d.host.redraw_all();
  d.settle();
  CHECK(above == held, "once");
  // the menu's edge follows the pointer, between its limits; the picture beside it gets none of it
  CHECK(d.host.mouse_button(0, true, 436, 100));
  d.settle(3);
  CHECK(d.host.cursor() == UiHost::Cursor::ResizeAcross);
  CHECK(d.host.mouse_moved(486, 100));
  d.settle(3);
  CHECK(width == 490, "%f", width);
  d.host.mouse_moved(690, 100);
  d.settle(3);
  CHECK(width == 640 && dones == 0, "%f", width);
  d.host.mouse_button(0, false, 690, 100);
  d.settle();
  CHECK(dones == 1, "%d", dones);
}

void test_dialogs() {
  int picked = -1, saved = 0, others = 0, yes = 0, behind = 0;
  Driver d(900, 600, 1, [&] {
    ui::set_dialog_words("Cancel", "Save");
    ui::set_dialog_place({0, 0, 500, 600});
    ui::Surface menu("menu", {0, 0, 500, 600});
    if (ui::pill("behind", {0, 0, 500, 600}, "Behind")) behind++;
  });
  d.settle();
  UiHost &h = d.host;
  const auto rows = [&] {
    ui::ask_choice("Quality", {"Low", "Balanced", "Best"}, 1, [&](int i) { picked = i; });
    d.settle();
  };
  // three rows of 42 px in the middle of 500 x 600: title, rows, Cancel
  rows();
  CHECK(h.dialog_open());
  CHECK(h.over(20, 20) && !h.over(700, 300), "it has the menu; the picture beside it is left alone");
  const float w = 340, box_h = 2 * 22 + ui::line_height({16.5f, true}) + 14 + 3 * 42 + 18 + 38,
              y0 = std::round((600 - box_h) / 2) + 22 + ui::line_height({16.5f, true}) + 14;
  d.click(250, y0 + 2 * 42 + 20);
  CHECK(picked == 2 && !h.dialog_open(), "%d", picked);
  CHECK(behind == 0, "nothing goes through to what is behind");
  rows();
  d.press(Key::Down);
  d.press(Key::Enter);
  CHECK(!h.dialog_open() && picked >= 0, "%d", picked);
  picked = -1;
  rows();
  d.press(Key::Escape);
  CHECK(!h.dialog_open() && picked == -1);
  rows();
  d.click(20, 20);
  CHECK(!h.dialog_open() && picked == -1 && behind == 0, "a click beside it closes it, and does no more");
  rows();
  d.click(250 + w / 2 - 22 - 20, y0 + 3 * 42 + 18 + 19);
  CHECK(!h.dialog_open() && picked == -1, "Cancel");
  d.click(250, 300);
  CHECK(behind == 1, "and the menu works again: %d", behind);

  // a number: letters are left out, a wrong one keeps it open, a right one closes it
  std::string got;
  const auto ask = [&](bool decimal) {
    ui::ask_number({"Keep", "GB", "20", decimal,
                    [&](const std::string &t) {
                      got = t;
                      if (std::atof(t.c_str()) > 100) return std::string("At most 100");
                      saved++;
                      return std::string();
                    },
                    "Use all", [&] { others++; }});
    d.settle(20);
  };
  ask(false);
  CHECK(h.wants_text());
  CHECK(h.key(Key::Other, true, 0) && h.text("1x5.0") && h.text("0"));
  d.settle(8);
  d.press(Key::Enter);
  CHECK(got == "1500" && saved == 0 && h.dialog_open(), "'%s'", got.c_str());
  d.press(Key::Backspace);
  d.press(Key::Enter);
  CHECK(h.dialog_open(), "'%s'", got.c_str());
  h.key(Key::A, true, kHeld);
  d.settle(4);
  h.key(Key::A, false, 0);
  h.text("42");
  d.settle(8);
  d.press(Key::Enter);
  CHECK(got == "42" && saved == 1 && !h.dialog_open(), "'%s' %d", got.c_str(), saved);
  d.settle();
  CHECK(!h.wants_text());
  ask(true);
  h.text("7,5");
  d.settle(8);
  d.press(Key::Enter);
  CHECK(got == "7.5", "'%s'", got.c_str());

  // one that asks the next thing
  ui::ask_choice("Quality", {"Custom"}, 0, [&](int) { ask(false); });
  d.settle();
  d.press(Key::Tab);
  d.press(Key::Escape);
  ui::ask_choice("Quality", {"Custom"}, 0,
                 [&](int) { ui::ask_confirm("Sure?", "Really.", "Delete", [&] { yes++; }, true); });
  d.settle();
  const float only = std::round((600 - (box_h - 2 * 42)) / 2) + 22 + ui::line_height({16.5f, true}) + 14;
  d.click(250, only + 20);
  CHECK(h.dialog_open(), "the second is open");
  d.press(Key::Enter);
  CHECK(yes == 0, "Enter does not delete");
  d.settle();

  // a number whose answer is another question: this one goes, that one stays
  ui::ask_number({"Keep",
                  "GB",
                  "5",
                  false,
                  [&](const std::string &) {
                    ui::ask_confirm("Sure?", "Really.", "Delete", [&] { yes++; });
                    return std::string();
                  },
                  "",
                  {}});
  d.settle(20);
  d.press(Key::Enter);
  CHECK(h.dialog_open() && !h.wants_text());
  d.click(250 + w / 2 + 10 - 22 - 30,
          300 + (2 * 22 + ui::line_height({16.5f, true}) + 14 + ui::line_height({13.5f}) + 18 + 38) / 2 - 22 - 19);
  CHECK(yes == 1 && !h.dialog_open(), "%d", yes);
  h.leave_keyboard();
  d.settle();
  ui::ask_confirm("Sure?", "Really.", "Yes", [&] { yes++; });
  d.settle();
  d.press(Key::Enter);
  CHECK(yes == 2 && !h.dialog_open(), "Enter says yes: %d", yes);

  // a notice: there for its time, then gone, with nothing to be drawn meanwhile
  const std::vector<uint8_t> before = copy(d.frame());
  ui::notice("Saved", 2);
  d.wait(0.5);
  CHECK(copy(d.frame()) != before);
  CHECK(d.host.wanted_at() > d.t + 0.5 && d.host.wanted_at() < d.t + 2.5, "%f", d.host.wanted_at() - d.t);
  d.wait(2.5);
  CHECK(copy(d.frame()) == before);
}

void test_tooltip() {
  Driver d(500, 300, 1, [&] {
    ui::Surface menu("menu", {0, 0, 500, 300});
    ui::pill("one", {20, 20, 120, 40}, "One");
    ui::tooltip("What it is for");
  });
  d.settle();
  d.host.mouse_moved(60, 40);
  d.settle();
  const std::vector<uint8_t> before = copy(d.frame());
  CHECK(d.host.wanted_at() < d.t + 0.6, "a frame is asked for when it is due");
  d.t = d.host.wanted_at();
  CHECK(copy(d.frame()) != before);
  d.host.mouse_moved(300, 200);
  d.settle();
  d.host.mouse_moved(60, 40);
  d.settle();
  CHECK(copy(d.frame()) == before, "it waits anew each time");
}

void test_text() {
  Driver d(600, 200, 1.25f, [] {});
  std::string seen;
  int cut = 0, lines = 0;
  float widest = 0, high = 0, one = 0;
  const std::string words =
      "Each picture shown whole. Off, it is drawn in strips as it is decoded.\nAnd averyveryverylongwordthatfitsnowhere \xc2\xb1\xc2\xb0\xe2\x88\x92\xe2\x80\x93\xe2\x80\xa6";
  d.build = [&] {
    ui::Surface menu("menu", {0, 0, 600, 200});
    cut = ui::text({0, 0, 100, 20}, "Short", ui::kDetail, skin::kText) +
          2 * ui::text({0, 20, 60, 20}, "Much too long for this", ui::kDetail, skin::kText);
    ImDrawList *l = ImGui::GetWindowDrawList();
    const int from = l->VtxBuffer.Size;
    high = ui::wrapped(300, 0, 120, words, ui::kDetail, skin::kText);
    one = ui::wrapped_height("x", ui::kDetail, 120);
    widest = 0;
    lines = 0;
    for (int i = from; i < l->VtxBuffer.Size; i++) widest = std::max(widest, l->VtxBuffer[i].pos.x);
    CHECK(high == ui::wrapped_height(words, ui::kDetail, 120));
  };
  const UiHost::Frame &f = d.frame();
  CHECK(cut == 1, "%d", cut);
  int past = 0;
  for (int y = 20; y < 40; y++)
    for (int x = 61; x < 290; x++) past += pixel(f, x, y) != 0;
  CHECK(past == 0, "cut off, it stays in its box: %d", past);
  CHECK(widest <= 421, "%f", widest);
  CHECK(high > 5 * one, "%f of %f", high, one);
}

// ------------------------------------------------------------------------------------------------ PNG
// Unpacks what png() packs (the fixed codes only), and takes the rows' differences back.
std::vector<uint8_t> unpacked(const std::vector<uint8_t> &file, int w, int h, int channels) {
  std::vector<uint8_t> data;
  for (size_t at = 8; at + 8 <= file.size();) {
    const size_t n = static_cast<size_t>(file[at]) << 24 | file[at + 1] << 16 | file[at + 2] << 8 | file[at + 3];
    if (std::memcmp(&file[at + 4], "IDAT", 4) == 0) data.insert(data.end(), &file[at + 8], &file[at + 8] + n);
    at += n + 12;
  }
  size_t bit = 16;  // after zlib's two bytes
  const auto bits = [&](int n) {
    int v = 0;
    for (int i = 0; i < n; i++, bit++) v |= (data[bit / 8] >> (bit % 8) & 1) << i;
    return v;
  };
  const auto more = [&](int v) { return v << 1 | bits(1); };
  if (bits(1) != 1 || bits(2) != 1) return {};
  std::vector<uint8_t> out;
  while (bit / 8 < data.size()) {
    int c = 0, s;
    for (int i = 0; i < 7; i++) c = more(c);
    if (c < 24) s = 256 + c;
    else if ((c = more(c)) >= 48 && c < 192) s = c - 48;
    else if (c >= 192 && c < 200) s = 280 + c - 192;
    else s = 144 + more(c) - 400;
    if (s == 256) break;
    if (s < 256) {
      out.push_back(static_cast<uint8_t>(s));
      continue;
    }
    static const int kLen[] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                               31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const int kDist[] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
                                193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    const int n = kLen[s - 257] + bits(s < 265 || s == 285 ? 0 : (s - 261) / 4);
    int back = 0;
    for (int i = 0; i < 5; i++) back = more(back);
    const size_t far = static_cast<size_t>(kDist[back] + bits(back < 4 ? 0 : back / 2 - 1));
    if (far > out.size()) return {};
    for (int i = 0; i < n; i++) out.push_back(out[out.size() - far]);
  }
  std::vector<uint8_t> px;
  const size_t line = static_cast<size_t>(w) * channels;
  if (out.size() != (line + 1) * h) return {};
  for (int y = 0; y < h; y++)
    for (size_t i = 0; i < line; i++)
      px.push_back(static_cast<uint8_t>(out[y * (line + 1) + 1 + i] + (y ? px[(y - 1) * line + i] : 0)));
  return px;
}

void test_png() {
  std::mt19937 rng(5);
  const int w = 301, h = 97;
  std::vector<uint8_t> px(static_cast<size_t>(w) * h * 4), want;
  for (size_t i = 0; i < px.size(); i += 4) {  // flat, noisy, and long repeats
    const bool noise = i / 4 / w % 3 == 0;
    for (int c = 0; c < 3; c++)
      px[i + c] = noise ? static_cast<uint8_t>(rng()) : static_cast<uint8_t>(i / 4 % w / 40 * 30);
    px[i + 3] = 255;
    want.insert(want.end(), &px[i], &px[i] + 3);
  }
  const std::vector<uint8_t> file = png(px.data(), w, h, static_cast<size_t>(w) * 4, 3);
  CHECK(unpacked(file, w, h, 3) == want, "%zu bytes", file.size());
  const uint8_t half[8] = {64, 0, 128, 128, 0, 0, 0, 0};
  CHECK(unpacked(png(half, 2, 1, 8, 4), 2, 1, 4) == std::vector<uint8_t>({128, 0, 255, 128, 0, 0, 0, 0}),
        "the alpha taken out of the colour again");
}

// ------------------------------------------------------------------------------------------------ SDL's events
void test_sdl() {
  SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");  // a window that is nowhere: the events are made here
  SDL_Window *window = SDL_Init(SDL_INIT_VIDEO) ? SDL_CreateWindow("test", 600, 300, SDL_WINDOW_HIDDEN) : nullptr;
  if (!window) {
    std::printf("SDL's events: not tested, it has no dummy window here (%s)\n", SDL_GetError());
    return;
  }
  {
    bool on = false;
    float high = 0;
    Driver d(600, 300, 1, [&] {
      ui::set_dialog_words("Cancel", "Save");
      ui::Surface menu("menu", {0, 0, 300, 300});
      ui::Page p("page", {0, 0, 300, 300});
      high = p.y();
      p.toggle("Switch", "", &on);
      p.gap(600);
    });
    SdlInput in(window, d.host);
    d.settle();
    const SDL_WindowID id = SDL_GetWindowID(window);
    const auto move = [&](float x, float y, SDL_WindowID w) {
      SDL_Event e{};
      e.type = SDL_EVENT_MOUSE_MOTION;
      e.motion.windowID = w;
      e.motion.x = x, e.motion.y = y;
      return in.event(e);
    };
    const auto button = [&](float x, float y, bool down, Uint8 which = SDL_BUTTON_LEFT) {
      SDL_Event e{};
      e.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
      e.button.windowID = id;
      e.button.button = which;
      e.button.down = down;
      e.button.x = x, e.button.y = y;
      return in.event(e);
    };
    const auto key = [&](SDL_Keycode k, bool down, SDL_Keymod mod = SDL_KMOD_NONE) {
      SDL_Event e{};
      e.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
      e.key.windowID = id;
      e.key.key = k;
      e.key.down = down;
      e.key.mod = mod;
      const bool taken = in.event(e);
      d.settle(4);
      in.after_frame();
      return taken;
    };
    CHECK(!move(100, 40, id + 7), "another window's");
    CHECK(!move(400, 40, id) && move(100, 40, id));
    CHECK(button(100, 40, true) && button(100, 40, false));
    d.settle();
    in.after_frame();
    CHECK(on);
    CHECK(!button(100, 40, true, SDL_BUTTON_X1), "a button it does not know is the app's");
    SDL_Event e{};
    e.type = SDL_EVENT_MOUSE_WHEEL;
    e.wheel.windowID = id;
    e.wheel.y = -1;  // towards the user: down the page
    CHECK(in.event(e));
    d.settle();
    CHECK(high < -30, "%f", high);
    CHECK(!key(SDLK_F11, true) && !key(SDLK_R, true, SDL_KMOD_LCTRL) && !key(SDLK_ESCAPE, true));
    CHECK(key(SDLK_TAB, true) && key(SDLK_TAB, false));
    CHECK(key(SDLK_SPACE, true) && key(SDLK_SPACE, false) && !on);
    // a field: SDL is asked for text, the letters go into it, and the clipboard is the system's
    std::string got;
    ui::ask_number({"Keep",
                    "GB",
                    "1",
                    false,
                    [&](const std::string &t) {
                      got = t;
                      return std::string();
                    },
                    "",
                    {}});
    d.settle(20);
    in.after_frame();
    CHECK(SDL_TextInputActive(window));
    CHECK(key(SDLK_R, true) && !key(SDLK_F11, true));
    SDL_SetClipboardText("37");
    CHECK(key(SDLK_V, true, kHeldSdl) && key(SDLK_V, false));
    e = {};
    e.type = SDL_EVENT_TEXT_INPUT;
    e.text.windowID = id;
    e.text.text = "5";
    CHECK(in.event(e));
    d.settle(8);
    CHECK(key(SDLK_RETURN, true) && key(SDLK_RETURN, false));
    CHECK(got == "375", "'%s'", got.c_str());
    CHECK(!SDL_TextInputActive(window), "and no longer");
  }
  SDL_DestroyWindow(window);
  SDL_Quit();
}

// ------------------------------------------------------------------------------------------------ speed
void speed() {
  // (the quickest of many: what else runs on the machine only ever adds)
  std::printf("ms: ImGui with the rasteriser, and the rasteriser alone\n");
  for (const bool large : {false, true}) {
    const float scale = large ? 2 : 1;
    const int w = large ? 900 : 480, h = large ? 2160 : 1440;
    Gallery g;
    g.hdzero_open = true;
    Driver d(w, h, scale, [&] { g.build(static_cast<float>(w), static_cast<float>(h)); });
    double t0 = seconds();
    d.frame();
    const double first = (seconds() - t0) * 1e3;
    d.settle();
    Raster r;
    r.draw(*ImGui::GetDrawData(), w, h);
    const auto time = [&](int rounds, bool changing, const auto &before) {
      double all = 1e9, alone = 1e9;
      for (int i = 0; i < rounds; i++) {
        before();
        t0 = seconds();
        const bool drew = !d.frame().changed.empty();
        const double t1 = seconds();
        r.draw(*ImGui::GetDrawData(), w, h);
        if (drew != changing) continue;  // (a switch begins to move in the frame after)
        all = std::min(all, (t1 - t0) * 1e3);
        alone = std::min(alone, (seconds() - t1) * 1e3);
      }
      return std::pair(all, alone);
    };
    const auto whole = time(300, true, [&] {
      d.host.redraw_all();
      r.forget();
    });
    const auto one = time(600, true, [&] { g.comb = !g.comb; });
    d.settle();
    r.draw(*ImGui::GetDrawData(), w, h);
    const auto still = time(600, false, [] {});
    std::printf(
        "%d x %d at %.0f %%, %d triangles: drawn whole %.2f, %.2f; one switch moving %.3f, %.3f; nothing changed %.3f, %.3f; the first frame, its glyphs made, %.1f\n",
        w, h, scale * 100, ImGui::GetDrawData()->TotalIdxCount / 3, whole.first, whole.second, one.first, one.second,
        still.first, still.second, first);
  }
}

}  // namespace

int main(int argc, char **argv) {
  const std::string what = argc > 1 ? argv[1] : "";
  if (what == "gallery") return gallery(argc > 2 ? argv[2] : "ui-gallery");
  if (what == "speed") {
    speed();
    return 0;
  }
  test_simple_shapes();
  test_against_plain();
  test_changes();
  test_menu_changes();
  test_routing();
  test_toggle_and_picker();
  test_slider();
  test_page();
  test_rows_that_appear();
  test_dialogs();
  test_tooltip();
  test_text();
  test_png();
  test_sdl();
  std::printf("%d failed\n", g_failed);
  return g_failed ? 1 : 0;
}
