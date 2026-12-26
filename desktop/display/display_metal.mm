// fpvDROID desktop: the picture on a Mac's screen, with Metal and a CAMetalLayer whose settings are ours.
//
// Three of the layer's settings decide the delay. displaySyncEnabled off: a present goes up at the window server's (in
// full screen the display's) next chance, not at a refresh of its own in the queue. Two drawables and not three: each
// one more is a refresh more in between. Opaque, so that in macOS's own full screen the layer can go to the display
// straight, past the window server. Others' measurements on Apple silicon, from a frame's coming to its presented time:
// 47 ms with the sync on, 14 without it and three drawables, 5 with two; 3 to 8 in full screen. MEASURED here (M1 Pro,
// its own 120 Hz screen, macOS 27, analog, 2026-12-26), from handing over to presentedTime: 13 ms in a window with the
// menu open, 2 in full screen. CAMetalDisplayLink is left alone: it adds two to five refreshes of its own.
//
// A drawable comes back with nothing known of what is in it, so all of the window is drawn for every present. That and
// the window server's own work for each (kernel_task's load) are why a strip does not have a present to itself: due().
//
// Written with ARC (display/libs.cmake). The shader is compiled when the display is made, from the text below: no step
// of the build needs Apple's Metal compiler.
#import <AppKit/AppKit.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "display.h"
#include "latency.h"
#include "log.h"

#if !__has_feature(objc_arc)
#error "display_metal.mm is written for ARC: -fobjc-arc"
#endif

namespace kp::desk {

namespace {

constexpr double kPresentsARefresh = 3;       // at most, with Vsync off
constexpr int kGiveUp = 3;                    // command buffers in a row that failed: the GPU is taken for lost
constexpr int kRoomMs = 100;                  // a present that was not waited for (wait_room) waits this long
constexpr size_t kMostWaiting = 16 << 20;     // bytes for the next present to bring along: more go ahead of it
constexpr size_t kLeastStaging = 256 << 10;

double now_s() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

std::string text_of(NSError *e) {
  const char *t = e.localizedDescription.UTF8String;
  return t ? t : "no reason given";
}

// ---- the shader ----
// One pass, each pixel once: the card, the picture with its layer, the menu's image over both. reference.cpp has the
// rules, and the rectangles' edges come as whole pixels, worked out once on the CPU. Catmull-Rom in 5 fetches: each
// pair of inner weights shares one linear fetch, and the four corners are left out (native/render/video_renderer.cpp
// says what that costs).
const char kShader[] = R"(
#include <metal_stdlib>
using namespace metal;

struct Scene {
  float4 pic;       // the picture's rectangle: left, top, 1 / width, 1 / height
  float4 card;
  float4 pic_in;    // the window's pixels it has: x0 y0 x1 y1
  float4 card_in;
  float2 pic_size;  // its texels
  float2 card_size;
  float pic_level, card_level;
  uint pic_cubic, card_cubic;
  uint with_layer, with_ui;
  // the picture's adjustments (native/render/picture_adjust.h AdjustTerms): the matrix's rows, then offset, power,
  // sharpen, and on (0 or 1)
  float4 adj_r0, adj_r1, adj_r2;
  float4 adj;
};

struct Corner {
  float4 at [[position]];
};

vertex Corner whole_window(uint nth [[vertex_id]]) {  // one triangle over all of it
  Corner c;
  c.at = float4(nth == 1 ? 3.0 : -1.0, nth == 2 ? -3.0 : 1.0, 0.0, 1.0);
  return c;
}

constexpr sampler smooth_sampler(coord::normalized, address::clamp_to_edge, filter::linear);

static float3 cubic(texture2d<float> t, float2 uv, float2 size) {
  const float2 pos = uv * size;
  const float2 p1 = floor(pos - 0.5) + 0.5;
  const float2 f = pos - p1;
  const float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
  const float2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
  const float2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
  const float2 w3 = f * f * (-0.5 + 0.5 * f);
  const float2 w12 = w1 + w2;
  const float2 t0 = (p1 - 1.0) / size;
  const float2 t3 = (p1 + 2.0) / size;
  const float2 t12 = (p1 + w2 / w12) / size;
  const float up = w12.x * w0.y, left = w0.x * w12.y, mid = w12.x * w12.y, right = w3.x * w12.y, down = w12.x * w3.y;
  const float3 c = t.sample(smooth_sampler, float2(t12.x, t0.y), level(0)).rgb * up
                 + t.sample(smooth_sampler, float2(t0.x, t12.y), level(0)).rgb * left
                 + t.sample(smooth_sampler, float2(t12.x, t12.y), level(0)).rgb * mid
                 + t.sample(smooth_sampler, float2(t3.x, t12.y), level(0)).rgb * right
                 + t.sample(smooth_sampler, float2(t12.x, t3.y), level(0)).rgb * down;
  return saturate(c / (up + left + mid + right + down));
}

static float3 image(texture2d<float> t, float2 uv, float2 size, bool enlarged) {
  return enlarged ? cubic(t, uv, size) : t.sample(smooth_sampler, uv, level(0)).rgb;
}

static bool within(float2 at, float4 box) { return all(at >= box.xy) && all(at < box.zw); }

// picture_adjust.h adjust_pixel; the mean of the four beside is read only when sharpened
static float3 adjusted(constant Scene &s, texture2d<float> t, float3 c, float2 uv) {
  if (s.adj.z > 0.0) {
    const float2 d = 1.0 / s.pic_size;
    const float3 around = 0.25 * (t.sample(smooth_sampler, uv - float2(d.x, 0.0), level(0)).rgb +
                                  t.sample(smooth_sampler, uv + float2(d.x, 0.0), level(0)).rgb +
                                  t.sample(smooth_sampler, uv - float2(0.0, d.y), level(0)).rgb +
                                  t.sample(smooth_sampler, uv + float2(0.0, d.y), level(0)).rgb);
    c += s.adj.z * (c - around);
  }
  c = saturate(float3(dot(s.adj_r0.xyz, c), dot(s.adj_r1.xyz, c), dot(s.adj_r2.xyz, c)) + s.adj.x);
  if (s.adj.y != 1.0) c = powr(c, float3(s.adj.y));
  return c;
}

fragment float4 composed(Corner in [[stage_in]], constant Scene &s [[buffer(0)]],
                         texture2d<float> pic [[texture(0)]], texture2d<float> card [[texture(1)]],
                         texture2d<float> over_pic [[texture(2)]], texture2d<float> ui [[texture(3)]]) {
  const float2 at = in.at.xy;  // the pixel's middle
  float4 over = float4(0.0);
  if (s.with_ui != 0) {
    const uint2 p = uint2(at);
    if (p.x < ui.get_width() && p.y < ui.get_height()) over = ui.read(p);
  }
  float3 c = float3(0.0);
  if (over.a < 1.0) {
    if (s.card_level > 0.0 && within(at, s.card_in))
      c = image(card, (at - s.card.xy) * s.card.zw, s.card_size, s.card_cubic != 0) * s.card_level;
    if (s.pic_level > 0.0 && within(at, s.pic_in)) {
      const float2 uv = (at - s.pic.xy) * s.pic.zw;
      float3 p = image(pic, uv, s.pic_size, s.pic_cubic != 0);
      if (s.adj.w != 0.0) p = adjusted(s, pic, p, uv);
      if (s.with_layer != 0) {
        const float4 l = over_pic.sample(smooth_sampler, uv, level(0));
        p = p * (1.0 - l.a) + l.rgb;
      }
      c += p * s.pic_level;
    }
  }
  return float4(c * (1.0 - over.a) + over.rgb, 1.0);
}
)";

struct alignas(16) Scene {  // the shader's, member for member
  float pic[4], card[4], pic_in[4], card_in[4];
  float pic_size[2], card_size[2];
  float pic_level = 0, card_level = 0;
  uint32_t pic_cubic = 0, card_cubic = 0, with_layer = 0, with_ui = 0;
  uint32_t pad[2] = {};      // (a float4 starts at a multiple of 16 bytes)
  float adj_r[3][4] = {};    // the adjustments' matrix by rows, the fourth of each unused
  float adj[4] = {};         // offset, power, sharpen, on
};
static_assert(sizeof(Scene) == 176 && offsetof(Scene, adj_r) == 112);

// ---- what others' threads say ----
// Metal's (a command buffer is done, a drawable was shown) and the main thread (the window). It outlives the display: a
// block of theirs may run after the display has gone.
class Word {
public:
  void finished(uint64_t nth, const char *failure) {
    if (failure) KP_LOGW("Metal: %s", failure);
    {
      std::lock_guard l(_m);
      _done = std::max(_done, nth);
      _failed = failure ? _failed + 1 : 0;
    }
    _cv.notify_all();
  }
  // host: MTLDrawable's presentedTime, on the clock of mach_absolute_time, in s; 0: it never was on the screen.
  // (steady_clock is another of the system's clocks, which goes on while the Mac sleeps: the two are read together for
  // the step between them.)
  void shown(uint64_t nth, double host) {
    const double to_steady = now_s() - CACurrentMediaTime();
    const int64_t ns = host > 0 ? std::llround((host + to_steady) * 1e9) : LatencyMeter::kDropped;
    std::lock_guard l(_m);
    _shown[nth % _shown.size()] = {nth, ns};
  }
  void window(bool visible, double hz) {
    {
      std::lock_guard l(_m);
      _visible = visible;
      if (hz > 0) _hz = hz;
    }
    _cv.notify_all();
  }

  int64_t shown_at(uint64_t nth) const {
    std::lock_guard l(_m);
    const Shown &s = _shown[nth % _shown.size()];
    return s.nth == nth ? s.ns : s.nth > nth ? LatencyMeter::kUnknown : LatencyMeter::kPending;
  }
  double hz() const {
    std::lock_guard l(_m);
    return _hz;
  }
  bool lost() const {
    std::lock_guard l(_m);
    return _failed >= kGiveUp;
  }
  // Fewer than `most` of the `given` command buffers are still to be done (and the window can be seen, where that is
  // asked for), or none ever will be. False: not within ms.
  bool wait(int ms, uint64_t given, uint64_t most, bool visible) {
    std::unique_lock l(_m);
    return _cv.wait_for(l, std::chrono::milliseconds(std::max(ms, 0)),
                        [&] { return _failed >= kGiveUp || ((_visible || !visible) && given - _done < most); });
  }

private:
  struct Shown {
    uint64_t nth = 0;
    int64_t ns = 0;
  };
  mutable std::mutex _m;
  std::condition_variable _cv;
  uint64_t _done = 0;  // the last command buffer that is
  int _failed = 0;     // ... and how many up to it did fail, one after another
  bool _visible = true;
  double _hz = 0;
  std::array<Shown, 256> _shown{};  // the latest presents: more than are ever under way
};

// Changes to the layer. The render thread has no run loop, which would end the transaction that such a change begins:
// it is ended here.
template <class F>
void change_layer(F &&f) {
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  f();
  [CATransaction commit];
}

// On the main thread, AppKit's: whether any of the layer's window can be seen, and how often its screen refreshes.
void look_at_window(CAMetalLayer *layer, const std::shared_ptr<Word> &word) {
  id view = layer.delegate;  // (AppKit makes a view its layer's delegate)
  if (![view isKindOfClass:[NSView class]]) return;
  NSWindow *window = static_cast<NSView *>(view).window;
  if (!window) return;
  NSScreen *screen = window.screen;
  word->window((window.occlusionState & NSWindowOcclusionStateVisible) != 0,
               screen ? static_cast<double>(screen.maximumFramesPerSecond) : 0.);
}

class MetalDisplay final : public Display {
public:
  ~MetalDisplay() override;
  bool open(const NativeWindow &w, int width, int height, bool vsync, std::string &why);

  const char *name() const override { return _layer ? "Metal" : "Metal (off screen)"; }
  bool resize(int width, int height) override;
  void set_vsync(bool on) override;
  bool wait_room(int timeout_ms) override;
  double due(double now) override;
  void picture(const uint8_t *rgbx, int width, int height, int y0, int y1) override;
  void layer(std::shared_ptr<const PictureLayer> l) override;
  void card(const uint8_t *rgbx, int width, int height) override;
  void ui(const uint8_t *rgba, int width, int height, size_t stride, const RectI *changed, int n) override;
  Presented present(const Composition &c, const RectI *changed, int n) override;
  int64_t shown_at(uint64_t nth) override { return _word->shown_at(nth); }
  bool gives_shown_times() const override { return _layer != nil; }
  float refresh_hz() override { return static_cast<float>(_word->hz()); }
  // Metal does not say whether a present went by way of the window server: nothing public does while the app runs
  // (Apple's Metal HUD and Instruments show it).
  Path path() override { return Path::Unknown; }
  bool read_back(std::vector<uint8_t> &rgbx, int &width, int &height) override;

private:
  struct Image {
    id<MTLTexture> tex = nil;
    int width = 0, height = 0;
  };
  struct Copy {
    id<MTLTexture> to;
    id<MTLBuffer> from;
    size_t at, line;  // where in `from` its first pixel is, and the bytes of a line there
    RectI r;          // where in `to` they go
  };
  struct Staging {
    id<MTLBuffer> buffer = nil;
    size_t at = 0;  // used up to here
  };

  bool make_pipeline(std::string &why);
  bool make_target();
  void set_layer(bool vsync);
  void watch_window();
  bool take_drawable();
  bool fit(Image &to, int width, int height);  // true: it is a new texture, with nothing in it
  void put(Image &to, const uint8_t *px, int width, int height, size_t stride, const RectI *part, int n);
  void send(const Image &to, const uint8_t *px, size_t stride, const RectI &r);
  void take_over_picture();
  Scene scene_of(const Composition &c) const;
  void copy(id<MTLCommandBuffer> work);
  void commit(id<MTLCommandBuffer> work);
  bool lost() const { return _broken || _word->lost(); }

  std::shared_ptr<Word> _word = std::make_shared<Word>();
  NSMutableArray *_watching = nil;  // of the window's notifications

  id<MTLDevice> _dev = nil;
  id<MTLCommandQueue> _queue = nil;
  id<MTLRenderPipelineState> _pipeline = nil;
  CAMetalLayer *_layer = nil;         // nil: off screen
  id<CAMetalDrawable> _drawable = nil;  // taken by wait_room, for the next present
  id<MTLTexture> _target = nil;       // off screen: what is drawn into
  bool _sized = false;                // the layer's drawables are of the window's size
  bool _broken = false;               // no memory for a texture or a buffer
  bool _whole = true;                 // off screen: nothing of the target is drawn yet
  bool _vsync = false;
  int _w = 0, _h = 0;
  double _last = 0;      // when the last present was handed over
  uint64_t _presents = 0;

  // What goes into the textures goes by way of a buffer and the GPU's own copy, in the command buffer of the present
  // that shows it: a texture written from the CPU (replaceRegion) would change under a present that is still being
  // drawn. One buffer for each command buffer that can be under way, and one that is being filled.
  static constexpr uint64_t kUnderWay = 2;
  uint64_t _most = kUnderWay;
  uint64_t _committed = 0;
  std::array<Staging, kUnderWay + 1> _staging{};
  std::vector<Copy> _copies;
  size_t _waiting = 0;  // the bytes in them

  Image _picture, _card, _over_picture, _ui, _nothing;
  std::shared_ptr<const PictureLayer> _over;
  uint64_t _over_seen = 0;
};

// ---- making it ----

bool MetalDisplay::make_pipeline(std::string &why) {
  NSError *error = nil;
  id<MTLLibrary> library = [_dev newLibraryWithSource:@(kShader) options:nil error:&error];
  if (!library) return why = "Metal's shader: " + text_of(error), false;
  MTLRenderPipelineDescriptor *d = [[MTLRenderPipelineDescriptor alloc] init];
  d.vertexFunction = [library newFunctionWithName:@"whole_window"];
  d.fragmentFunction = [library newFunctionWithName:@"composed"];
  d.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
  _pipeline = [_dev newRenderPipelineStateWithDescriptor:d error:&error];
  if (!_pipeline) return why = "Metal's pipeline: " + text_of(error), false;
  return true;
}

// Off screen. (Private and read by way of a buffer: on a Mac with a GPU of its own no texture is shared with the CPU.)
bool MetalDisplay::make_target() {
  _target = nil;
  _whole = true;
  if (_w <= 0 || _h <= 0) return true;
  MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                              width:static_cast<NSUInteger>(_w)
                                                                             height:static_cast<NSUInteger>(_h)
                                                                          mipmapped:NO];
  d.usage = MTLTextureUsageRenderTarget;
  d.storageMode = MTLStorageModePrivate;
  _target = [_dev newTextureWithDescriptor:d];
  return _target != nil;
}

void MetalDisplay::set_layer(bool vsync) {
  change_layer([&] {
    _layer.device = _dev;
    _layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
    _layer.framebufferOnly = YES;
    _layer.maximumDrawableCount = 2;
    _layer.allowsNextDrawableTimeout = YES;  // nil after a second, where a hidden window gives none
    _layer.displaySyncEnabled = vsync;
    if (!_layer.opaque) _layer.opaque = YES;
    // (colorspace stays nil: the bytes go to the screen as they are, as on the other systems)
  });
}

// A window that is hidden or covered gives no drawables, and asking for one stands still for a second: so nothing is
// asked of one. AppKit says what becomes of a window on the main thread, to whoever listens.
void MetalDisplay::watch_window() {
  __weak CAMetalLayer *weak = _layer;
  const std::shared_ptr<Word> word = _word;
  void (^look)(NSNotification *) = ^(NSNotification *note) {
    (void)note;
    CAMetalLayer *layer = weak;
    if (layer) look_at_window(layer, word);
  };
  dispatch_async(dispatch_get_main_queue(), ^{
    look(nil);
  });
  _watching = [NSMutableArray array];
  NSNotificationCenter *center = [NSNotificationCenter defaultCenter];
  for (NSNotificationName name in @[
         NSWindowDidChangeOcclusionStateNotification, NSWindowDidChangeScreenNotification,
         NSApplicationDidChangeScreenParametersNotification
       ])
    [_watching addObject:[center addObserverForName:name object:nil queue:nil usingBlock:look]];
}

// Off screen, NativeWindow::window may name a GPU: its number (as Metal counts them) + 1.
bool MetalDisplay::open(const NativeWindow &w, int width, int height, bool vsync, std::string &why) {
  @autoreleasepool {
    _w = std::max(width, 0), _h = std::max(height, 0);
    _vsync = vsync;
    if (w.kind == NativeWindow::Kind::Metal) {
      _layer = (__bridge CAMetalLayer *)w.window;
      if (![_layer isKindOfClass:[CAMetalLayer class]]) return _layer = nil, why = "Not a Metal layer", false;
      _dev = _layer.preferredDevice;  // that of the screen the window is on, where a Mac has more than one GPU
      if (!_dev) _dev = MTLCreateSystemDefaultDevice();
    } else if (const auto gpu = reinterpret_cast<intptr_t>(w.window)) {
      NSArray<id<MTLDevice>> *all = MTLCopyAllDevices();
      if (gpu > 0 && static_cast<NSUInteger>(gpu) <= all.count) _dev = all[static_cast<NSUInteger>(gpu - 1)];
    } else {
      _dev = MTLCreateSystemDefaultDevice();
    }
    if (!_dev) return why = "This Mac has no GPU that Metal can use", false;
    _queue = [_dev newCommandQueue];
    if (!_queue) return why = "Metal gives no command queue", false;
    if (!make_pipeline(why)) return false;
    // (a texture for each place of the shader's that has nothing to show)
    const uint8_t clear[4] = {};
    put(_nothing, clear, 1, 1, 4, nullptr, -1);
    if (_layer) {
      set_layer(vsync);
      watch_window();
    } else {
      _most = 1;  // room again means drawn (wait_room)
      if (!make_target()) return why = "No texture to draw into", false;
    }
    if (_broken) return why = "No memory on the GPU", false;
    return true;
  }
}

MetalDisplay::~MetalDisplay() {
  @autoreleasepool {
    for (id token in _watching) [[NSNotificationCenter defaultCenter] removeObserver:token];
    _drawable = nil;
  }
}

// ---- the window ----

bool MetalDisplay::resize(int width, int height) {
  @autoreleasepool {
    _w = std::max(width, 0), _h = std::max(height, 0);
    _drawable = nil;  // it is of the old size
    _sized = false;
    return _layer ? true : make_target();
  }
}

void MetalDisplay::set_vsync(bool on) {
  @autoreleasepool {
    _vsync = on;
    if (_layer) change_layer([&] { _layer.displaySyncEnabled = on; });
  }
}

// ---- when ----

// The next drawable. It may stand still for up to a second, and give nil then: nothing may be locked that others wait
// for.
bool MetalDisplay::take_drawable() {
  if (_drawable) return true;
  if (!_sized) {
    change_layer([&] { _layer.drawableSize = CGSizeMake(_w, _h); });
    _sized = true;
  }
  _drawable = [_layer nextDrawable];
  return _drawable != nil;
}

// The drawable is taken here and not in present(): with both of them on their way to the screen that is where the
// waiting is, and what the decoder finishes meanwhile is to be in this present.
bool MetalDisplay::wait_room(int timeout_ms) {
  @autoreleasepool {
    if (lost()) return true;  // present() says so
    if (!_word->wait(timeout_ms, _committed, _most, _layer != nil)) return false;
    if (!_layer || _w <= 0 || _h <= 0 || lost()) return true;
    return take_drawable();
  }
}

double MetalDisplay::due(double now) {
  (void)now;
  if (_vsync || !_layer) return 0;
  const double hz = _word->hz();
  return _last + 1 / (kPresentsARefresh * (hz > 0 ? hz : 60));
}

// ---- what is shown ----

bool MetalDisplay::fit(Image &to, int width, int height) {
  if (to.tex && to.width == width && to.height == height) return false;
  MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                              width:static_cast<NSUInteger>(width)
                                                                             height:static_cast<NSUInteger>(height)
                                                                          mipmapped:NO];
  d.usage = MTLTextureUsageShaderRead;
  d.storageMode = MTLStorageModePrivate;
  to.tex = [_dev newTextureWithDescriptor:d];
  to.width = width, to.height = height;
  if (!to.tex) _broken = true;
  return true;
}

// px: the image's first pixel; its n parts are new, or all of it (n < 0, or another size than it had).
void MetalDisplay::put(Image &to, const uint8_t *px, int width, int height, size_t stride, const RectI *part, int n) {
  if (!px || width <= 0 || height <= 0) return;
  const RectI all{0, 0, width, height};
  if (fit(to, width, height) || n < 0) part = &all, n = 1;
  for (int i = 0; i < n; i++) {
    const RectI r = part[i].cut(all);
    if (!r.empty()) send(to, px + static_cast<size_t>(r.y0) * stride + static_cast<size_t>(r.x0) * 4, stride, r);
  }
}

// px: the first pixel of r.
void MetalDisplay::send(const Image &to, const uint8_t *px, size_t stride, const RectI &r) {
  if (!to.tex) return;
  // Too much for the next present to bring along (the menu goes on changing while the window is hidden, and nothing is
  // presented then): it goes ahead
  if (_waiting > kMostWaiting && _word->wait(1000, _committed, _most, false)) {
    id<MTLCommandBuffer> work = [_queue commandBuffer];
    copy(work);
    commit(work);
  }
  const size_t line = static_cast<size_t>(r.width()) * 4, bytes = line * static_cast<size_t>(r.height());
  Staging &s = _staging[_committed % _staging.size()];
  if (!s.buffer || s.at + bytes > s.buffer.length) {
    // (the one before stays alive for as long as copies out of it are to be made)
    const size_t before = s.buffer ? s.buffer.length : 0;
    s.buffer = [_dev newBufferWithLength:std::max({2 * before, bytes, kLeastStaging})
                                 options:MTLResourceStorageModeShared | MTLResourceCPUCacheModeWriteCombined];
    s.at = 0;
    if (!s.buffer) {
      _broken = true;
      return;
    }
  }
  uint8_t *out = static_cast<uint8_t *>(s.buffer.contents) + s.at;
  for (size_t y = 0; y < static_cast<size_t>(r.height()); y++) std::memcpy(out + line * y, px + stride * y, line);
  _copies.push_back({to.tex, s.buffer, s.at, line, r});
  s.at += bytes;
  _waiting += bytes;
}

void MetalDisplay::picture(const uint8_t *rgbx, int width, int height, int y0, int y1) {
  @autoreleasepool {
    const RectI lines{0, y0, width, y1};
    put(_picture, rgbx, width, height, static_cast<size_t>(std::max(width, 0)) * 4, &lines, 1);
  }
}

void MetalDisplay::layer(std::shared_ptr<const PictureLayer> l) {
  if (l == _over) return;
  _over = std::move(l);
  _over_seen = 0;
}

void MetalDisplay::take_over_picture() {
  if (!_over) return;
  if (fit(_over_picture, _over->width, _over->height)) _over_seen = 0;
  _over->changes(_over_seen, [&](int lo, int hi, const uint8_t *px) {
    send(_over_picture, px, static_cast<size_t>(_over->width) * 4, {0, lo, _over->width, hi});
  });
}

void MetalDisplay::card(const uint8_t *rgbx, int width, int height) {
  @autoreleasepool {
    put(_card, rgbx, width, height, static_cast<size_t>(std::max(width, 0)) * 4, nullptr, -1);
  }
}

void MetalDisplay::ui(const uint8_t *rgba, int width, int height, size_t stride, const RectI *changed, int n) {
  @autoreleasepool {
    put(_ui, rgba, width, height, stride, changed, n);
  }
}

// ---- drawing ----

// The composition as the shader takes it: reference.cpp's rules for which pixels an image has, and for its filter.
Scene MetalDisplay::scene_of(const Composition &c) const {
  Scene s{};
  const auto whole = [](float v) { return static_cast<int>(std::lround(v)); };
  const RectI stage{whole(c.clip.x), whole(c.clip.y), whole(c.clip.x + c.clip.w), whole(c.clip.y + c.clip.h)};
  const RectI clip = stage.cut({0, 0, _w, _h});
  // the first pixel whose middle is not short of the edge
  const auto first = [](double edge) { return static_cast<float>(std::ceil(edge - 0.5)); };
  const auto place = [&](const Image &m, const Rect &r, float (&at)[4], float (&in)[4], float (&size)[2],
                         uint32_t &cubic) {
    if (!m.tex || r.w <= 0 || r.h <= 0) return false;
    at[0] = r.x, at[1] = r.y, at[2] = 1 / r.w, at[3] = 1 / r.h;
    in[0] = std::max(static_cast<float>(clip.x0), first(r.x));
    in[1] = std::max(static_cast<float>(clip.y0), first(r.y));
    in[2] = std::min(static_cast<float>(clip.x1), first(r.x + r.w));
    in[3] = std::min(static_cast<float>(clip.y1), first(r.y + r.h));
    size[0] = static_cast<float>(m.width), size[1] = static_cast<float>(m.height);
    cubic = r.w >= size[0] || r.h >= size[1];
    return true;
  };
  const float gain = _picture.tex ? std::clamp(c.gain, 0.f, 1.f) : 0.f;
  if (place(_picture, c.picture, s.pic, s.pic_in, s.pic_size, s.pic_cubic))
    s.pic_level = gain * std::clamp(c.bright, 0.f, 1.f);
  if (place(_card, c.card, s.card, s.card_in, s.card_size, s.card_cubic)) s.card_level = 1 - gain;
  s.with_layer = _over && _over_picture.tex;
  s.with_ui = c.ui && _ui.tex;
  if (const AdjustTerms t = adjust_terms(c.adjust); t.on) {
    for (int r = 0; r < 3; r++)
      for (int k = 0; k < 3; k++) s.adj_r[r][k] = t.m[k * 3 + r];
    s.adj[0] = t.offset, s.adj[1] = t.power, s.adj[2] = t.sharpen, s.adj[3] = 1;
  }
  return s;
}

void MetalDisplay::copy(id<MTLCommandBuffer> work) {
  if (_copies.empty()) return;
  id<MTLBlitCommandEncoder> blit = [work blitCommandEncoder];
  for (const Copy &k : _copies)
    [blit copyFromBuffer:k.from
               sourceOffset:k.at
          sourceBytesPerRow:k.line
        sourceBytesPerImage:0
                 sourceSize:MTLSizeMake(static_cast<NSUInteger>(k.r.width()), static_cast<NSUInteger>(k.r.height()), 1)
                  toTexture:k.to
           destinationSlice:0
           destinationLevel:0
          destinationOrigin:MTLOriginMake(static_cast<NSUInteger>(k.r.x0), static_cast<NSUInteger>(k.r.y0), 0)];
  [blit endEncoding];
}

// Fewer than _most are under way (Word::wait): the buffer that is filled from here on is then no longer read.
void MetalDisplay::commit(id<MTLCommandBuffer> work) {
  const uint64_t nth = ++_committed;
  const std::shared_ptr<Word> word = _word;
  [work addCompletedHandler:^(id<MTLCommandBuffer> done) {
    const bool failed = done.status == MTLCommandBufferStatusError;
    word->finished(nth, failed ? text_of(done.error).c_str() : nullptr);
  }];
  [work commit];
  _copies.clear();
  _waiting = 0;
  _staging[_committed % _staging.size()].at = 0;
}

Display::Presented MetalDisplay::present(const Composition &c, const RectI *changed, int n) {
  using Result = Presented::Result;
  @autoreleasepool {
    Presented p;
    p.t = now_s();
    if (lost()) return p.result = Result::Lost, p;
    if (c.gain > 0) take_over_picture();  // (before there is room: it may use some of it, send())
    if (_w <= 0 || _h <= 0 || !_word->wait(kRoomMs, _committed, _most, _layer != nil) || (_layer && !take_drawable()))
      return p.result = Result::Skipped, p;

    // Off screen what was drawn stays in the target, and only what has changed is drawn, as on the other systems; a
    // drawable is drawn whole
    const RectI window{0, 0, _w, _h};
    std::vector<RectI> parts;
    const bool whole = n < 0 || _whole;
    for (int i = 0; !whole && i < n; i++)
      if (const RectI r = changed[i].cut(window); !r.empty()) parts.push_back(r);
    if (!whole && parts.empty()) return p;  // it is all there already
    if (whole || _layer) parts.assign(1, window);

    const Scene scene = scene_of(c);
    id<MTLCommandBuffer> work = [_queue commandBuffer];
    copy(work);
    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = _layer ? _drawable.texture : _target;
    pass.colorAttachments[0].loadAction = whole || _layer ? MTLLoadActionDontCare : MTLLoadActionLoad;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLRenderCommandEncoder> draw = [work renderCommandEncoderWithDescriptor:pass];
    [draw setRenderPipelineState:_pipeline];
    [draw setFragmentBytes:&scene length:sizeof scene atIndex:0];
    [draw setFragmentTexture:_picture.tex ? _picture.tex : _nothing.tex atIndex:0];
    [draw setFragmentTexture:_card.tex ? _card.tex : _nothing.tex atIndex:1];
    [draw setFragmentTexture:_over_picture.tex ? _over_picture.tex : _nothing.tex atIndex:2];
    [draw setFragmentTexture:_ui.tex ? _ui.tex : _nothing.tex atIndex:3];
    for (const RectI &r : parts) {
      if (!_layer)
        [draw setScissorRect:MTLScissorRect{static_cast<NSUInteger>(r.x0), static_cast<NSUInteger>(r.y0),
                                            static_cast<NSUInteger>(r.width()), static_cast<NSUInteger>(r.height())}];
      [draw drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    }
    [draw endEncoding];
    if (_layer) {
      const uint64_t nth = ++_presents;
      const std::shared_ptr<Word> word = _word;
      [_drawable addPresentedHandler:^(id<MTLDrawable> shown) {
        word->shown(nth, shown.presentedTime);
      }];
      [work presentDrawable:_drawable];
      p.id = nth;
    }
    commit(work);
    _drawable = nil;
    _whole = false;
    p.t = _last = now_s();
    return p;
  }
}

bool MetalDisplay::read_back(std::vector<uint8_t> &rgbx, int &width, int &height) {
  @autoreleasepool {
    if (!_target || lost()) return false;
    const size_t line = static_cast<size_t>(_w) * 4, bytes = line * static_cast<size_t>(_h);
    id<MTLBuffer> out = [_dev newBufferWithLength:bytes options:MTLResourceStorageModeShared];
    if (!out) return false;
    id<MTLCommandBuffer> work = [_queue commandBuffer];
    id<MTLBlitCommandEncoder> blit = [work blitCommandEncoder];
    [blit copyFromTexture:_target
                     sourceSlice:0
                     sourceLevel:0
                    sourceOrigin:MTLOriginMake(0, 0, 0)
                      sourceSize:MTLSizeMake(static_cast<NSUInteger>(_w), static_cast<NSUInteger>(_h), 1)
                        toBuffer:out
               destinationOffset:0
          destinationBytesPerRow:line
        destinationBytesPerImage:bytes];
    [blit endEncoding];
    [work commit];
    [work waitUntilCompleted];  // (the presents before it are done by then: a queue's work is done in its order)
    if (work.status != MTLCommandBufferStatusCompleted) return false;
    width = _w, height = _h;
    rgbx.resize(bytes);
    const uint8_t *s = static_cast<const uint8_t *>(out.contents);
    for (size_t i = 0; i < bytes; i += 4) {  // from B G R A
      rgbx[i] = s[i + 2], rgbx[i + 1] = s[i + 1], rgbx[i + 2] = s[i];
      rgbx[i + 3] = 255;
    }
    return true;
  }
}

}  // namespace

std::unique_ptr<Display> make_display(const NativeWindow &w, int width, int height, bool vsync, std::string &why) {
  if (w.kind != NativeWindow::Kind::Metal && w.kind != NativeWindow::Kind::Offscreen) {
    why = "Not a window of this system";
    return nullptr;
  }
  auto d = std::make_unique<MetalDisplay>();
  if (!d->open(w, width, height, vsync, why)) return nullptr;
  return d;
}

}  // namespace kp::desk
