// fpvDROID desktop: the screen. The decode threads hand it the picture's lines as they come, the main thread the menu's
// image and the settings of the view; its own thread draws them on the window (Display), each strip of the picture as soon
// as it is there. What the Android app's screen decides (native/render/screen.h) it decides the same way: a stale picture is
// dimmed and fades into the NO SIGNAL card, unless it is held while the adapter is opened again; and how old the picture is
// when it goes up is measured (native/render/latency.h).
//
// Nobody waits for the render thread but attach(), detach() and the destructor, and it waits for nobody: the main thread
// may stand still for as long as the user holds the window's title bar.
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "display.h"
#include "latency.h"
#include "video.h"

namespace kp::desk {

class Screen {
public:
  // Makes the Display: make_display, or a test's stand-in.
  using Factory = std::function<std::unique_ptr<Display>(const NativeWindow &, int width, int height, bool vsync, std::string &why)>;
  // on_thread: called once on the render thread as it starts (its priority: platform/).
  explicit Screen(Factory make = make_display, std::function<void()> on_thread = {});
  ~Screen();
  Screen(const Screen &) = delete;
  Screen &operator=(const Screen &) = delete;

  // ---- the window (main thread) ----
  // Draw on w from now on. Kind::None, or detach(): on nothing. Returns once the render thread has let go of the window
  // before, which may then be destroyed.
  void attach(const NativeWindow &w, int width, int height);
  void detach() { attach({}, 0, 0); }
  void resize(int width, int height);  // at once; the render thread takes it up with its next look
  void redraw();                       // the window has to be drawn again (it was covered, its scale changed)
  // Something is wrong with the display (it could not be made): why, "" when it is well.
  std::string trouble() const;

  // ---- the picture (any thread) ----
  // A frame's new lines, up with the next present: all of them, or a strip's. Copied. When they finish a picture, its
  // number, else 0 (native/render/handover.h PictureHandover::post).
  uint64_t post(const Frame &f);
  // The picture stays, dimmed once it is stale, for up to ms, and clear() does nothing meanwhile: for an adapter being
  // opened again. The next frame ends it. 0: no longer.
  void hold(int ms);
  // No picture any more: the card, until the next frame. Frames still on their way are refused for a moment.
  void clear();
  // How many times the picture has come up or gone: odd while there is one.
  int64_t picture_generation() const;

  // ---- what is around it (any thread) ----
  void set_vsync(bool on);
  void set_view(const ViewOpts &v);
  // The picture's adjustments (native/render/picture_adjust.h).
  void set_adjust(const PictureAdjust &a);
  // The part of the window the picture has: beside the menu, or all of it. In pixels.
  void set_stage(const Rect &stage);
  // What the card says where there is no picture: the chosen channel ("R8"), or "" for NO SIGNAL.
  void set_card_label(const std::string &label);
  // The menu's image (Display::ui: premultiplied RGBA, the window's size). What changed is copied before it returns.
  // Null: no menu at all.
  void set_ui(const uint8_t *rgba, int width, int height, size_t stride, const RectI *changed, int n);
  // A moving test picture in place of video.
  void test_card(bool on);

  // ---- how it does (any thread) ----
  struct Status {
    std::string display;        // Display::name(); "": none
    Display::Path path = Display::Path::Unknown;
    float refresh_hz = 0;
    int presents = 0;           // in the last second
    float draw_ms = 0;          // the mean time of one: from the look at what is new to its present handed over
    float draw_slow_ms = 0;     // ... one in a hundred took longer than this
  };
  Status status() const;
  // The picture's delay over the last second (native/render/latency.h).
  LatencyStats latency() const;

private:
  struct Impl;
  std::unique_ptr<Impl> _i;
};

}  // namespace kp::desk
