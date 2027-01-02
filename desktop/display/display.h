// fpvDROID desktop: the picture on one system's screen. A Display owns the window's swap chain and the GPU's copies of
// what is shown, and draws all of it in one pass, each pixel once: the picture (scaled, with HDZero's OSD over it), or the
// NO SIGNAL card, and the menu's image over both. There is one for each system (display_d3d11.cpp, display_gles.cpp,
// display_metal.mm); Screen (screen.h) decides what is drawn and when, and calls it from its render thread alone.
//
// Why the menu is drawn in here and not in a window of its own: a second surface over the picture's can put the whole
// window back through the system's compositor, a refresh or two later. Why only the changed parts are drawn: a strip of
// the picture goes up several hundred times a second, and an integrated GPU has not the time for the whole window each time
// (MEASURED, 2560 x 1440 on a Ryzen's: 1.23 ms the whole, 0.05 to 0.15 ms a strip's band).
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "layout.h"
#include "picture_adjust.h"
#include "picture_layer.h"

namespace kp::desk {

// The window to draw on, as the toolkit gives it out.
struct NativeWindow {
  enum class Kind { None, Win32, Wayland, X11, Metal, Offscreen } kind = Kind::None;
  void *window = nullptr;   // HWND; wl_surface *; the X11 Window as a pointer-sized number; CAMetalLayer *
  void *display = nullptr;  // wl_display *; X11's Display *; else null
  // Offscreen: no window at all, the same drawing into a texture (Display::read_back), for the tests
};

// Everything that is on screen, in the window's pixels from its top left.
struct Composition {
  int width = 0, height = 0;    // the window
  Rect picture{0, 0, 0, 0};     // where all of the picture goes: it may reach outside `clip` (Crop, a size over 100 %)
  Rect card{0, 0, 0, 0};        // ... and all of the NO SIGNAL card
  Rect clip{0, 0, 0, 0};        // the part of the window those two may cover (the stage: beside the menu, or all of it)
  float gain = 0;               // 1: the picture; 0: the card; between, the two cross-faded
  float bright = 1;             // the picture's own brightness (a stale one is dimmed)
  bool ui = false;              // the menu's image over it (it is as large as the window)
  PictureAdjust adjust = {};    // the picture's adjustments (native/render/picture_adjust.h): not the card's, nor the layer's
  bool operator==(const Composition &) const = default;
};

class Display {
public:
  // How what is presented reaches the screen: straight, or by way of the system's compositor (a refresh or two later).
  enum class Path { Unknown, Direct, Composited };
  struct Presented {
    enum class Result {
      Ok,
      Skipped,  // nothing was shown (the window is hidden, no buffer was to be had): all of it is to be drawn next time
      Lost,     // the device or the surface is gone: a new Display is needed
    } result = Result::Ok;
    double t = 0;         // when it was handed over (steady clock, s)
    double expected = 0;  // when it is expected on the screen, at its middle (0: not known)
    uint64_t id = 0;      // for shown_at (0: none)
  };

  virtual ~Display() = default;
  Display(const Display &) = delete;
  Display &operator=(const Display &) = delete;

  virtual const char *name() const = 0;  // for the log and the Signal tab: "Direct3D 11", "OpenGL ES (Wayland)", "Metal"

  // The window's size in pixels is now this. What was on it is gone: the next present is told to draw everything.
  virtual bool resize(int width, int height) = 0;
  // Vsync on: each present waits for the display's refresh, whole. Off: it goes up at once, torn where the system can.
  virtual void set_vsync(bool on) = 0;

  // Returns once another present would be taken without waiting, or after timeout_ms (false). Called before the newest rows
  // of the picture are taken, so that what comes while it waits is in the next present.
  virtual bool wait_room(int timeout_ms) = 0;
  // When rows that are waiting should go up (steady clock, s): 0: now. A display whose compositor takes one frame a
  // refresh says when that is; one that knows where the scan is can say when the next present is worth making.
  virtual double due(double now) { (void)now; return 0; }

  // The picture: width x height, R G B X, line 0 first; only its lines [y0, y1) are new (all, with a new size).
  virtual void picture(const uint8_t *rgbx, int width, int height, int y0, int y1) = 0;
  // What lies over the picture from now on, stretched over all of it (HDZero's OSD); null: nothing.
  virtual void layer(std::shared_ptr<const PictureLayer> l) = 0;
  // The NO SIGNAL card, R G B X.
  virtual void card(const uint8_t *rgbx, int width, int height) = 0;
  // The menu's image: the window's size, R G B A with the colour already multiplied by the alpha, `stride` bytes a line.
  // Only what is in the n rectangles of `changed` is new (all of it, with a new size).
  virtual void ui(const uint8_t *rgba, int width, int height, size_t stride, const RectI *changed, int n) = 0;

  // Draws c and presents it. changed: the parts of the window where it differs from what was presented last (n < 0: all of
  // it is to be drawn). A display whose buffers do not keep what was in them draws more than that, as it needs.
  virtual Presented present(const Composition &c, const RectI *changed, int n) = 0;

  // When present `id` was on the screen (steady clock, ns), or one of LatencyMeter's codes (latency.h).
  virtual int64_t shown_at(uint64_t id);
  // False: shown_at never knows.
  virtual bool gives_shown_times() const { return false; }
  virtual float refresh_hz() = 0;  // of the screen the window is on; 0: not known
  virtual Path path() = 0;         // of the latest presents
  // What was last presented, as R G B X, for the tests. False: this one cannot (only Offscreen has to).
  virtual bool read_back(std::vector<uint8_t> &rgbx, int &width, int &height);

protected:
  Display() = default;
};

// This system's display on `w`, width x height pixels. Null when it cannot be: `why` says it in a line for the log.
// low_latency false: Vsync on.
std::unique_ptr<Display> make_display(const NativeWindow &w, int width, int height, bool vsync, std::string &why);

// What every Display is to draw, worked out on the CPU, pixel by pixel: the tests hold each of them against this.
// picture, card: R G B X; layer: R G B A; ui: premultiplied R G B A, c.width x c.height; any of them may be null.
struct Pixels {
  const uint8_t *px = nullptr;
  int width = 0, height = 0;
};
void compose_reference(const Composition &c, const Pixels &picture, const Pixels &layer, const Pixels &card, const Pixels &ui,
                       std::vector<uint8_t> &rgbx);

}  // namespace kp::desk
