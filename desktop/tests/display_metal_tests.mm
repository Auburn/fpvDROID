// display/display_metal.mm on a layer that is in no window, for want of one: how it asks for drawables and gives them
// back, and what it makes of the layer's settings. What it draws is display_tests.cpp's to look at, off screen. 77
// where there is no GPU that Metal can use.
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "display/display.h"
#include "latency.h"

using namespace kp;
using namespace kp::desk;
using Result = Display::Presented::Result;

namespace {

int failures = 0;

#define CHECK(ok, ...)                              \
  do {                                              \
    if (!(ok)) {                                    \
      std::printf("FAILED (line %d): ", __LINE__);  \
      std::printf(__VA_ARGS__);                     \
      std::printf("\n");                            \
      failures++;                                   \
    }                                               \
  } while (0)

double now_s() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// Presents once there is room; false: not within three seconds.
bool show(Display &d, const Composition &c, Display::Presented &p) {
  for (const double until = now_s() + 3; now_s() < until;) {
    if (!d.wait_room(100)) continue;
    p = d.present(c, nullptr, -1);
    if (p.result != Result::Skipped) return p.result == Result::Ok;
  }
  return false;
}

Composition whole(int w, int h) {
  const kp::desk::Rect all{0, 0, static_cast<float>(w), static_cast<float>(h)};  // (macOS has a Rect too)
  Composition c;
  c.width = w, c.height = h;
  c.picture = c.card = c.clip = all;
  c.gain = 1;
  c.ui = true;
  return c;
}

// (as the render thread does it: on a thread without a run loop)
void on_a_layer(CAMetalLayer *layer) {
  NativeWindow n;
  n.kind = NativeWindow::Kind::Metal;
  n.window = (__bridge void *)layer;
  std::string why;
  auto d = make_display(n, 320, 200, false, why);
  CHECK(d, "no display: %s", why.c_str());
  if (!d) return;
  CHECK(!layer.displaySyncEnabled, "Vsync is on");
  CHECK(layer.maximumDrawableCount == 2, "%d drawables", static_cast<int>(layer.maximumDrawableCount));
  CHECK(layer.framebufferOnly && layer.opaque, "the layer is not opaque, or is for more than drawing");
  CHECK(d->gives_shown_times(), "a layer tells when a present was shown");

  // A strip of the picture and a place of the menu's image in each: far more of them than there are buffers for
  std::vector<uint8_t> picture(160 * 120 * 4, 90), menu(320 * 200 * 4, 0);
  d->picture(picture.data(), 160, 120, 0, 120);
  d->ui(menu.data(), 320, 200, 320 * 4, nullptr, -1);
  Composition c = whole(320, 200);
  Display::Presented p;
  uint64_t last = 0;
  for (int k = 0; k < 200; k++) {
    const int y = k * 8 % 120;
    d->picture(picture.data(), 160, 120, y, y + 8);
    const RectI place{k % 300, k % 180, k % 300 + 20, k % 180 + 20};
    d->ui(menu.data(), 320, 200, 320 * 4, &place, 1);
    if (!show(*d, c, p)) {
      CHECK(false, "present %d was not taken", k);
      return;
    }
    CHECK(p.id == last + 1 && p.t > 0 && p.t <= now_s(), "present %d: number %llu, at %f", k,
          static_cast<unsigned long long>(p.id), p.t);
    last = p.id;
  }
  // A present's answer: shown at some time, or never. (Whether one comes for a layer that no window shows is macOS's
  // to say. LatencyMeter gives a present up after half a second.)
  int64_t at = LatencyMeter::kPending;
  for (const double until = now_s() + 1; at == LatencyMeter::kPending && now_s() < until;) {
    at = d->shown_at(last);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  if (at < 0) std::printf("of a layer in no window: %s\n", at == LatencyMeter::kDropped ? "never shown" : "no answer");
  else CHECK(std::abs(static_cast<double>(at) * 1e-9 - now_s()) < 10, "shown at %lld", static_cast<long long>(at));
  CHECK(d->shown_at(last + 1) == LatencyMeter::kPending, "a present to come");
  const double due = d->due(now_s());
  CHECK(due > p.t && due < p.t + 0.02, "the next one is due %f s after the last", due - p.t);

  // Another size: the drawables are of it from the next present on
  CHECK(d->resize(641, 399), "resize");
  c = whole(641, 399);
  menu.assign(641 * 399 * 4, 0);
  d->ui(menu.data(), 641, 399, 641 * 4, nullptr, -1);
  CHECK(show(*d, c, p), "a present after the resize");
  CHECK(layer.drawableSize.width == 641 && layer.drawableSize.height == 399, "the drawables are %.0f x %.0f",
        layer.drawableSize.width, layer.drawableSize.height);
  CHECK(d->resize(0, 0) && d->present(c, nullptr, -1).result == Result::Skipped, "a window of no size shows nothing");
  CHECK(d->resize(100, 100), "resize");

  d->set_vsync(true);
  CHECK(layer.displaySyncEnabled, "Vsync on");
  CHECK(d->due(now_s()) == 0, "with Vsync on the display's refresh is waited for, nothing else");
  c = whole(100, 100);
  c.ui = false;
  for (int k = 0; k < 5; k++) CHECK(show(*d, c, p), "Vsync on: present %d", k);

  // Pictures and menu that nobody ever presents (a hidden window) must not pile up
  menu.assign(1024 * 1024 * 4, 0);
  for (int k = 0; k < 40; k++) d->ui(menu.data(), 1024, 1024, 1024 * 4, nullptr, -1);
  CHECK(show(*d, c, p), "a present after 160 MB of them");

  // Let go of, and another one on the same layer straight after
  d.reset();
  d = make_display(n, 64, 64, false, why);
  CHECK(d && show(*d, whole(64, 64), p), "a second display on the layer: %s", why.c_str());
}

}  // namespace

int main() {
  @autoreleasepool {
    if (!MTLCreateSystemDefaultDevice()) {
      std::printf("no GPU that Metal can use\n");
      return 77;
    }
    CAMetalLayer *layer = [CAMetalLayer layer];
    std::thread([layer] {
      @autoreleasepool {
        on_a_layer(layer);
      }
    }).join();
    NativeWindow n;
    n.kind = NativeWindow::Kind::Metal;
    n.window = (__bridge void *)[CALayer layer];
    std::string why;
    CHECK(!make_display(n, 64, 64, false, why) && !why.empty(), "a layer that is not Metal's is taken");
  }
  std::printf(failures ? "%d failed\n" : "all well\n", failures);
  return failures ? 1 : 0;
}
