// fpvDROID desktop: the picture on a Windows screen, with Direct3D 11 and a DXGI swap chain of our own.
//
// The shortest way to the screen Windows has (drawing into the buffer on show is refused): flip-model presents with
// tearing allowed. Where the window has a plane of the display hardware to itself, or covers the screen, such a present
// shows from the line the monitor is scanning out just then; else the system's compositor (DWM) takes it, one or two
// refreshes later (path()). MEASURED on an RTX 3080 Ti at 240 Hz, an ordinary window: 540 strips a second went
// straight up, each into the refresh already running; by way of the compositor 9 ms later. The compositor takes what is
// there at a refresh, whatever came before it: MEASURED, a present was shown two refreshes after the end of the one it
// was made in, wherever in that one it was made. So what comes between two is held for the last moments (due()).
//
// Flip-SEQUENTIAL, because its buffers keep their pixels: a present names the rectangles that were drawn (Present1),
// and DXGI brings the rest of that buffer up to date from the one before it. What that asks for: every pixel in the
// named rectangles drawn anew, and none outside them touched (draw(): one opaque pass, scissored to each).
//
// The waitable object at latency 1 also with tearing: a GPU that cannot keep up would else queue presents, and the
// picture grow older with no word of it.
//
// The way of finding the GPU, the waitable object together with tearing and the use of the scan's place follow Play
// RX's low-latency viewer (tools/lowlat.cpp there, GPL-2.0).
#include <windows.h>

#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <dwmapi.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>

#include "display.h"
#include "log.h"
#include "refresh_times.h"

namespace kp::desk {

namespace {

using Microsoft::WRL::ComPtr;

// Three: with two, the next buffer to draw into is the one on show until the last present has taken its place, and
// drawing may have to wait for that. A third costs its memory, and one more band for DXGI to copy at each present.
constexpr UINT kBuffers = 3;
constexpr DXGI_FORMAT kTarget = DXGI_FORMAT_B8G8R8A8_UNORM;  // what the display hardware takes everywhere
constexpr DXGI_FORMAT kImage = DXGI_FORMAT_R8G8B8A8_UNORM;   // the decoder's bytes, and the menu's
constexpr size_t kMaxRects = 16;                             // more are drawn as one
constexpr double kLookS = 0.5;    // how often path(), the monitor and its GPU are looked at
constexpr double kTimesS = 0.05;  // ... and when the refreshes are and presents were shown
constexpr double kStuckS = 0.5;   // no room for a present this long: it is no longer waited for

double now_s() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// The performance counter as steady_clock has it (the same counter from the same zero).
double qpc_s(LONGLONG ticks) {
  static const double hz = [] {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return static_cast<double>(f.QuadPart);
  }();
  return static_cast<double>(ticks) / hz;
}

std::string failed(const char *what, HRESULT hr) {
  char line[160];
  std::snprintf(line, sizeof line, "%s failed: 0x%08lx", what, static_cast<unsigned long>(hr));
  return line;
}

bool same(const LUID &a, const LUID &b) { return a.LowPart == b.LowPart && a.HighPart == b.HighPart; }

// ---- the shader ----
// One pass over what changed, each pixel written once: the card, the picture with its layer, the menu's image. The
// rectangles' edges come as whole pixels, worked out once on the CPU. compose_reference (reference.cpp) has the rules.
//
// Catmull-Rom in 5 fetches: each pair of inner weights shares one linear fetch, and the four corners are left out
// (native/render/video_renderer.cpp, which says what that costs).
const char kShader[] = R"(
cbuffer Scene : register(b0) {
  float4 u_pic;       // the picture's rectangle: left, top, 1 / width, 1 / height
  float4 u_card;
  float4 u_pic_in;    // the window's pixels it has: x0 y0 x1 y1
  float4 u_card_in;
  float2 u_pic_size;  // its texels
  float2 u_card_size;
  float u_pic_level, u_card_level;
  uint u_pic_cubic, u_card_cubic;
  uint u_layer, u_ui;
  // the picture's adjustments (native/render/picture_adjust.h AdjustTerms): the matrix's rows, then offset, power,
  // sharpen, and on (0 or 1)
  float4 u_adj_r0, u_adj_r1, u_adj_r2;
  float4 u_adj;
};
Texture2D t_pic : register(t0);
Texture2D t_card : register(t1);
Texture2D t_layer : register(t2);
Texture2D t_ui : register(t3);
SamplerState s_linear : register(s0);

float4 vs(uint id : SV_VertexID) : SV_Position {  // one triangle over the whole window; the scissor cuts it
  return float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0, 1);
}

float3 cubic(Texture2D t, float2 uv, float2 size) {
  float2 pos = uv * size;
  float2 p1 = floor(pos - 0.5) + 0.5;
  float2 f = pos - p1;
  float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
  float2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
  float2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
  float2 w3 = f * f * (-0.5 + 0.5 * f);
  float2 w12 = w1 + w2;
  float2 t0 = (p1 - 1.0) / size;
  float2 t3 = (p1 + 2.0) / size;
  float2 t12 = (p1 + w2 / w12) / size;
  float up = w12.x * w0.y, left = w0.x * w12.y, mid = w12.x * w12.y, right = w3.x * w12.y, down = w12.x * w3.y;
  float3 c = t.SampleLevel(s_linear, float2(t12.x, t0.y), 0).rgb * up
           + t.SampleLevel(s_linear, float2(t0.x, t12.y), 0).rgb * left
           + t.SampleLevel(s_linear, float2(t12.x, t12.y), 0).rgb * mid
           + t.SampleLevel(s_linear, float2(t3.x, t12.y), 0).rgb * right
           + t.SampleLevel(s_linear, float2(t12.x, t3.y), 0).rgb * down;
  return saturate(c / (up + left + mid + right + down));
}

bool within(float2 at, float4 box) { return all(at >= box.xy) && all(at < box.zw); }

// picture_adjust.h adjust_pixel; around: the mean of the four beside, read only when sharpened
float3 adjusted(float3 c, float2 uv) {
  float2 t = 1.0 / u_pic_size;
  [branch] if (u_adj.z > 0) {
    float3 around = 0.25 * (t_pic.SampleLevel(s_linear, uv - float2(t.x, 0), 0).rgb +
                            t_pic.SampleLevel(s_linear, uv + float2(t.x, 0), 0).rgb +
                            t_pic.SampleLevel(s_linear, uv - float2(0, t.y), 0).rgb +
                            t_pic.SampleLevel(s_linear, uv + float2(0, t.y), 0).rgb);
    c += u_adj.z * (c - around);
  }
  c = saturate(float3(dot(u_adj_r0.xyz, c), dot(u_adj_r1.xyz, c), dot(u_adj_r2.xyz, c)) + u_adj.x);
  [branch] if (u_adj.y != 1) c = pow(c, u_adj.y);
  return c;
}

float4 ps(float4 pos : SV_Position) : SV_Target {
  float2 at = pos.xy;  // the pixel's middle
  float4 over = 0;
  [branch] if (u_ui) over = t_ui.Load(int3(at, 0));
  float3 c = 0;
  [branch] if (over.a < 1) {
    [branch] if (u_card_level > 0 && within(at, u_card_in)) {
      float2 uv = (at - u_card.xy) * u_card.zw;
      float3 k;
      [branch] if (u_card_cubic) k = cubic(t_card, uv, u_card_size);
      else k = t_card.SampleLevel(s_linear, uv, 0).rgb;
      c = k * u_card_level;
    }
    [branch] if (u_pic_level > 0 && within(at, u_pic_in)) {
      float2 uv = (at - u_pic.xy) * u_pic.zw;
      float3 p;
      [branch] if (u_pic_cubic) p = cubic(t_pic, uv, u_pic_size);
      else p = t_pic.SampleLevel(s_linear, uv, 0).rgb;
      [branch] if (u_adj.w != 0) p = adjusted(p, uv);
      [branch] if (u_layer) {
        float4 l = t_layer.SampleLevel(s_linear, uv, 0);
        p = p * (1 - l.a) + l.rgb;
      }
      c += p * u_pic_level;
    }
  }
  return float4(c * (1 - over.a) + over.rgb, 1);
}
)";

struct Scene {  // the shader's
  float pic[4], card[4], pic_in[4], card_in[4];
  float pic_size[2], card_size[2];
  float pic_level, card_level;
  uint32_t pic_cubic, card_cubic, layer, ui;
  uint32_t pad[2];      // (a float4 starts at a multiple of 16 bytes)
  float adj_r[3][4];    // the adjustments' matrix by rows, the fourth of each unused
  float adj[4];         // offset, power, sharpen, on
};
static_assert(sizeof(Scene) % 16 == 0);
static_assert(offsetof(Scene, adj_r) == 112 && sizeof(Scene) == 176);

// ---- an image on the GPU ----
struct Texture {
  ComPtr<ID3D11Texture2D> tex;
  ComPtr<ID3D11ShaderResourceView> view;
  int width = 0, height = 0;

  explicit operator bool() const { return view != nullptr; }

  // Lines [y0, y1) and columns [x0, x1) of what `px` points at the first pixel of; all of it with a new size.
  HRESULT put(ID3D11Device *dev, ID3D11DeviceContext *ctx, const uint8_t *px, int w, int h, size_t stride,
              const RectI *part, int n) {
    const RectI all{0, 0, w, h};
    if (!tex || w != width || h != height) {
      *this = {};
      const D3D11_TEXTURE2D_DESC d{UINT(w), UINT(h), 1, 1, kImage, {1, 0}, D3D11_USAGE_DEFAULT,
                                   D3D11_BIND_SHADER_RESOURCE, 0, 0};
      const D3D11_SUBRESOURCE_DATA from{px, UINT(stride), 0};
      HRESULT hr = dev->CreateTexture2D(&d, &from, &tex);
      if (SUCCEEDED(hr)) hr = dev->CreateShaderResourceView(tex.Get(), nullptr, &view);
      if (FAILED(hr)) {
        *this = {};
        return hr;
      }
      width = w, height = h;
      return S_OK;
    }
    if (n < 0) part = &all, n = 1;
    for (int i = 0; i < n; i++) {
      const RectI r = part[i].cut(all);
      if (r.empty()) continue;
      const D3D11_BOX box{UINT(r.x0), UINT(r.y0), 0, UINT(r.x1), UINT(r.y1), 1};
      ctx->UpdateSubresource(tex.Get(), 0, &box, px + size_t(r.y0) * stride + size_t(r.x0) * 4, UINT(stride), 0);
    }
    return S_OK;
  }
};

// ---- the monitor a window is on ----
struct Monitor {
  HMONITOR handle = nullptr;
  std::array<wchar_t, CCHDEVICENAME> device{};
  RECT area{};
  bool has_gpu = false;       // it is known which GPU drives it (not over Remote Desktop)
  LUID gpu{};                 // that one
  double hz = 0;              // 0: not known
  bool window_planes = true;  // the hardware can show a window by a plane of its own (true also where it does not say)
};

double refresh_of(const wchar_t *device) {
  // as a fraction (59.94); EnumDisplaySettings has whole numbers only
  UINT32 np = 0, nm = 0;
  if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) == ERROR_SUCCESS) {
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(np);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(nm);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths.data(), &nm, modes.data(), nullptr) == ERROR_SUCCESS)
      for (UINT32 i = 0; i < np; i++) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME name{};
        name.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof name, paths[i].sourceInfo.adapterId,
                       paths[i].sourceInfo.id};
        if (DisplayConfigGetDeviceInfo(&name.header) != ERROR_SUCCESS) continue;
        if (wcscmp(name.viewGdiDeviceName, device) != 0) continue;
        const DISPLAYCONFIG_RATIONAL r = paths[i].targetInfo.refreshRate;
        if (r.Numerator && r.Denominator) return static_cast<double>(r.Numerator) / r.Denominator;
      }
  }
  DEVMODEW mode{};
  mode.dmSize = sizeof mode;
  if (EnumDisplaySettingsW(device, ENUM_CURRENT_SETTINGS, &mode) && mode.dmDisplayFrequency > 1)
    return mode.dmDisplayFrequency;
  return 0;
}

// `adapter`: the GPU that drives it, where that is known
Monitor look_at(IDXGIFactory1 *factory, HMONITOR handle, ComPtr<IDXGIAdapter1> *adapter) {
  Monitor m;
  m.handle = handle;
  MONITORINFOEXW info{};
  info.cbSize = sizeof info;
  if (!GetMonitorInfoW(handle, &info)) return m;
  std::copy(std::begin(info.szDevice), std::end(info.szDevice), m.device.begin());
  m.area = info.rcMonitor;
  m.hz = refresh_of(info.szDevice);
  ComPtr<IDXGIAdapter1> a;
  for (UINT i = 0; factory->EnumAdapters1(i, a.ReleaseAndGetAddressOf()) == S_OK; i++) {
    ComPtr<IDXGIOutput> out;
    for (UINT j = 0; a->EnumOutputs(j, out.ReleaseAndGetAddressOf()) == S_OK; j++) {
      DXGI_OUTPUT_DESC od{};
      DXGI_ADAPTER_DESC1 ad{};
      if (FAILED(out->GetDesc(&od)) || od.Monitor != handle || FAILED(a->GetDesc1(&ad))) continue;
      m.has_gpu = true;
      m.gpu = ad.AdapterLuid;
      ComPtr<IDXGIOutput6> out6;
      UINT can = 0;
      if (SUCCEEDED(out.As(&out6)) && SUCCEEDED(out6->CheckHardwareCompositionSupport(&can)))
        m.window_planes = can & DXGI_HARDWARE_COMPOSITION_SUPPORT_FLAG_WINDOWED;
      if (adapter) *adapter = a;
      return m;
    }
  }
  return m;
}

// ---- which parts of the window are drawn ----
// The rectangles cut to the window, none of them over another (each pixel is to be written once, and DXGI is to be told
// of it once). Few enough to be drawn one by one.
std::vector<RectI> tidy(const RectI *changed, int n, const RectI &window) {
  const auto area = [](const RectI &r) { return int64_t(r.width()) * r.height(); };
  std::vector<RectI> out;
  for (int i = 0; i < n; i++) {
    RectI r = changed[i].cut(window);
    if (r.empty()) continue;
    for (size_t k = 0; k < out.size();) {
      const RectI both = r.with(out[k]);
      if (r.cut(out[k]).empty() && area(both) > area(r) + area(out[k])) {
        k++;
        continue;
      }
      r = both;  // larger now: it may reach others that were clear of it
      out.erase(out.begin() + static_cast<std::ptrdiff_t>(k));
      k = 0;
    }
    out.push_back(r);
  }
  if (out.size() > kMaxRects) {
    RectI all = out[0];
    for (const RectI &r : out) all = all.with(r);
    out.assign(1, all);
  }
  return out;
}

class D3d11Display final : public Display {
public:
  ~D3d11Display() override;
  bool open(const NativeWindow &w, int width, int height, bool vsync, std::string &why);

  const char *name() const override { return _hwnd ? "Direct3D 11" : "Direct3D 11 (off screen)"; }
  bool resize(int width, int height) override;
  void set_vsync(bool on) override;
  bool wait_room(int timeout_ms) override;
  double due(double now) override;
  void picture(const uint8_t *rgbx, int width, int height, int y0, int y1) override;
  void layer(std::shared_ptr<const PictureLayer> l) override;
  void card(const uint8_t *rgbx, int width, int height) override;
  void ui(const uint8_t *rgba, int width, int height, size_t stride, const RectI *changed, int n) override;
  Presented present(const Composition &c, const RectI *changed, int n) override;
  float refresh_hz() override { return static_cast<float>(_monitor.hz); }
  Path path() override { return _path; }
  bool read_back(std::vector<uint8_t> &rgbx, int &width, int &height) override;

private:
  HRESULT make_device(IDXGIAdapter1 *adapter, bool on_cpu);
  DXGI_ADAPTER_DESC gpu() const;
  bool make_pipeline(std::string &why);
  HRESULT make_target();
  bool lose(const char *what, HRESULT hr);  // false, always
  bool visible() const;
  void take_layer();
  void draw(const Composition &c, const std::vector<RectI> &parts);
  // Now and then: is the window on another GPU's monitor (then _lost), and how do its presents reach the screen
  void look(double now);
  void look_at_times(double now);
  double expect(double t, const std::vector<RectI> &parts) const;
  void look_at_composition(double now);

  HWND _hwnd = nullptr;  // null: off screen
  int _w = 0, _h = 0;
  bool _vsync = false, _tearing = false;
  bool _lost = false;
  bool _whole = true;  // what is on show is not what the caller was told is: all of it is drawn next

  ComPtr<IDXGIFactory2> _factory;
  ComPtr<ID3D11Device> _dev;
  ComPtr<ID3D11DeviceContext> _ctx;
  ComPtr<IDXGISwapChain1> _chain;
  ComPtr<IDXGISwapChainMedia> _media;
  HANDLE _room_object = nullptr;
  bool _room = false;      // _room_object was waited for, and no present has used that up
  double _presented = 0;   // the last one
  ComPtr<ID3D11Texture2D> _target;  // the buffer to draw into: with a swap chain always its buffer 0
  ComPtr<ID3D11RenderTargetView> _rtv;
  ComPtr<ID3D11Query> _drawn;  // off screen: what is drawn is done
  bool _drawing = false;

  ComPtr<ID3D11VertexShader> _vs;
  ComPtr<ID3D11PixelShader> _ps;
  ComPtr<ID3D11Buffer> _scene;
  Scene _scene_now{};
  bool _scene_set = false;
  ComPtr<ID3D11SamplerState> _sampler;
  ComPtr<ID3D11RasterizerState> _raster;

  Texture _picture, _card, _ui, _layer_tex;
  std::shared_ptr<const PictureLayer> _layer;
  uint64_t _layer_seen = 0;

  Monitor _monitor;
  LUID _made_for{};  // the GPU whose monitors this can draw on: the one of the monitor it was made on, else its own
  POINT _origin{};  // the window's top left on the desktop
  Path _path = Path::Unknown;
  double _next_look = 0, _next_times = 0;
  // The refreshes: the monitor's, by DXGI's account of what was shown; and the compositor's, whose beat is that of the
  // fastest monitor there is, whichever the window is on
  Refreshes _scans, _composes;
  double _composes_from = 0;  // when that was asked
  // How long after a present its refresh began, by DXGI's account (a few of the latest)
  struct Handed {
    UINT count = 0;
    double t = 0;
  };
  std::array<Handed, 64> _handed{};
  std::array<double, 9> _delays{};
  size_t _delay_n = 0;
  UINT _delay_of = 0;
};

// ---- making it ----

// on_cpu: with Windows' own renderer, which is also what is left where no GPU will do
HRESULT D3d11Display::make_device(IDXGIAdapter1 *adapter, bool on_cpu) {
  const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
                                      D3D_FEATURE_LEVEL_10_0};
  const auto make = [&](IDXGIAdapter1 *a, D3D_DRIVER_TYPE type) {
    // No threads of the driver's own: it would pass each strip on to one of them, which has not this thread's priority.
    // MEASURED with every core busy, a 32-line band until it was drawn: one in a hundred took longer than 1.8 to 2.6 ms
    // on an RTX 3080 Ti and 3.1 to 6.6 on a Ryzen's GPU; without such threads 0.4 to 1.4 and 0.5. (Windows' own
    // renderer draws with its threads, and keeps them.)
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    if (type != D3D_DRIVER_TYPE_WARP) flags |= D3D11_CREATE_DEVICE_PREVENT_INTERNAL_THREADING_OPTIMIZATIONS;
    return D3D11CreateDevice(a, type, nullptr, flags, levels, UINT(std::size(levels)), D3D11_SDK_VERSION,
                             _dev.ReleaseAndGetAddressOf(), nullptr, _ctx.ReleaseAndGetAddressOf());
  };
  HRESULT hr = E_FAIL;
  if (adapter) hr = make(adapter, D3D_DRIVER_TYPE_UNKNOWN);
  if (FAILED(hr) && !on_cpu) hr = make(nullptr, D3D_DRIVER_TYPE_HARDWARE);
  if (FAILED(hr)) hr = make(nullptr, D3D_DRIVER_TYPE_WARP);
  return hr;
}

DXGI_ADAPTER_DESC D3d11Display::gpu() const {
  ComPtr<IDXGIDevice> device;
  ComPtr<IDXGIAdapter> on;
  DXGI_ADAPTER_DESC d{};
  if (SUCCEEDED(_dev.As(&device)) && SUCCEEDED(device->GetAdapter(&on))) on->GetDesc(&d);
  return d;
}

bool D3d11Display::make_pipeline(std::string &why) {
  ComPtr<ID3DBlob> code[2], errors;
  const char *entry[2] = {"vs", "ps"}, *model[2] = {"vs_4_0", "ps_4_0"};
  for (int i = 0; i < 2; i++) {
    const HRESULT hr = D3DCompile(kShader, sizeof kShader - 1, "display", nullptr, nullptr, entry[i], model[i],
                                  D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code[i], errors.ReleaseAndGetAddressOf());
    if (FAILED(hr)) {
      why = failed("D3DCompile", hr);
      if (errors) why += std::string(": ") + static_cast<const char *>(errors->GetBufferPointer());
      return false;
    }
  }
  HRESULT hr = _dev->CreateVertexShader(code[0]->GetBufferPointer(), code[0]->GetBufferSize(), nullptr, &_vs);
  if (SUCCEEDED(hr)) hr = _dev->CreatePixelShader(code[1]->GetBufferPointer(), code[1]->GetBufferSize(), nullptr, &_ps);
  const D3D11_BUFFER_DESC buffer{sizeof(Scene), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
  if (SUCCEEDED(hr)) hr = _dev->CreateBuffer(&buffer, nullptr, &_scene);
  D3D11_SAMPLER_DESC sampler{};
  sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
  sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  sampler.ComparisonFunc = D3D11_COMPARISON_NEVER;
  sampler.MaxLOD = D3D11_FLOAT32_MAX;
  if (SUCCEEDED(hr)) hr = _dev->CreateSamplerState(&sampler, &_sampler);
  D3D11_RASTERIZER_DESC raster{};
  raster.FillMode = D3D11_FILL_SOLID;
  raster.CullMode = D3D11_CULL_NONE;
  raster.DepthClipEnable = TRUE;
  raster.ScissorEnable = TRUE;
  if (SUCCEEDED(hr)) hr = _dev->CreateRasterizerState(&raster, &_raster);
  if (FAILED(hr)) why = failed("The drawing's setup", hr);
  return SUCCEEDED(hr);
}

HRESULT D3d11Display::make_target() {
  HRESULT hr;
  if (_chain) {
    // Direct3D 11 keeps buffer 0 the one to draw into, whichever of them that is after a present
    hr = _chain->GetBuffer(0, IID_PPV_ARGS(_target.ReleaseAndGetAddressOf()));
  } else {
    const D3D11_TEXTURE2D_DESC d{UINT(_w), UINT(_h), 1, 1, kTarget, {1, 0}, D3D11_USAGE_DEFAULT,
                                 D3D11_BIND_RENDER_TARGET, 0, 0};
    hr = _dev->CreateTexture2D(&d, nullptr, _target.ReleaseAndGetAddressOf());
  }
  if (SUCCEEDED(hr)) hr = _dev->CreateRenderTargetView(_target.Get(), nullptr, _rtv.ReleaseAndGetAddressOf());
  _whole = true;
  return hr;
}

// Off screen, NativeWindow::window may name a GPU: its number (as DXGI counts them) + 1, or -1 for Windows' own
// renderer on the CPU.
bool D3d11Display::open(const NativeWindow &w, int width, int height, bool vsync, std::string &why) {
  _w = std::max(width, 0), _h = std::max(height, 0);
  _vsync = vsync;
  HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&_factory));
  if (FAILED(hr)) return why = failed("CreateDXGIFactory1", hr), false;

  if (w.kind == NativeWindow::Kind::Offscreen) {
    const auto which = reinterpret_cast<intptr_t>(w.window);
    ComPtr<IDXGIAdapter1> adapter;
    if (which > 0 && FAILED(hr = _factory->EnumAdapters1(UINT(which - 1), &adapter)))
      return why = failed("There is no such GPU: EnumAdapters1", hr), false;
    hr = make_device(adapter.Get(), which < 0);
    if (FAILED(hr)) return why = failed("D3D11CreateDevice", hr), false;
    if (!make_pipeline(why)) return false;
    KP_LOGD("display: off screen on %ls", gpu().Description);
    const D3D11_QUERY_DESC query{D3D11_QUERY_EVENT, 0};
    hr = _dev->CreateQuery(&query, &_drawn);
    if (SUCCEEDED(hr) && _w > 0 && _h > 0) hr = make_target();
    if (FAILED(hr)) return why = failed("The texture to draw into", hr), false;
    return true;
  }

  _hwnd = static_cast<HWND>(w.window);
  if (!IsWindow(_hwnd)) return why = "There is no such window", false;
  // The device on the GPU that drives the window's monitor: from another one, what is presented is copied across and
  // always goes through the compositor.
  ComPtr<IDXGIAdapter1> adapter;
  _monitor = look_at(_factory.Get(), MonitorFromWindow(_hwnd, MONITOR_DEFAULTTONEAREST), &adapter);
  _scans.period = _monitor.hz > 0 ? 1 / _monitor.hz : 0;
  hr = make_device(adapter.Get(), false);
  if (FAILED(hr)) return why = failed("D3D11CreateDevice", hr), false;
  if (!make_pipeline(why)) return false;
  _made_for = _monitor.has_gpu ? _monitor.gpu : gpu().AdapterLuid;

  ComPtr<IDXGIFactory5> factory5;
  BOOL tearing = FALSE;
  if (SUCCEEDED(_factory.As(&factory5)) &&
      SUCCEEDED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof tearing)))
    _tearing = tearing;

  DXGI_SWAP_CHAIN_DESC1 d{};
  d.Width = UINT(std::max(_w, 1));  // 0 would be the window's size, whatever that is by now
  d.Height = UINT(std::max(_h, 1));
  d.Format = kTarget;
  d.SampleDesc.Count = 1;
  d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  d.BufferCount = kBuffers;
  d.Scaling = DXGI_SCALING_NONE;  // while the window is resized its old picture keeps its size, rather than stretch
  d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
  d.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
  d.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT | (_tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);
  hr = _factory->CreateSwapChainForHwnd(_dev.Get(), _hwnd, &d, nullptr, nullptr, &_chain);
  if (FAILED(hr)) return why = failed("CreateSwapChainForHwnd", hr), false;
  // Alt+Enter would take it to exclusive full screen, where tearing is refused
  _factory->MakeWindowAssociation(_hwnd, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
  ComPtr<IDXGISwapChain2> chain2;
  if (SUCCEEDED(hr = _chain.As(&chain2))) hr = chain2->SetMaximumFrameLatency(1);
  if (FAILED(hr)) return why = failed("SetMaximumFrameLatency", hr), false;
  _room_object = chain2->GetFrameLatencyWaitableObject();
  _chain.As(&_media);
  if (FAILED(hr = make_target())) return why = failed("The swap chain's buffer", hr), false;

  KP_LOGI("display: Direct3D 11 on %ls, %d x %d at %.2f Hz, tearing %s, planes for windows %s", gpu().Description, _w,
          _h, _monitor.hz, _tearing ? "yes" : "no", _monitor.window_planes ? "yes" : "no");
  return true;
}

D3d11Display::~D3d11Display() {
  if (_room_object) CloseHandle(_room_object);
  // A window takes a new flip-model swap chain only once the one before is gone, and Direct3D puts that off until its
  // commands are flushed
  _rtv.Reset();
  _target.Reset();
  _media.Reset();
  _chain.Reset();
  if (_ctx) {
    _ctx->ClearState();
    _ctx->Flush();
  }
}

bool D3d11Display::lose(const char *what, HRESULT hr) {
  if (!_lost) {
    const HRESULT reason = _dev ? _dev->GetDeviceRemovedReason() : S_OK;
    KP_LOGW("display: %s (the device: 0x%08lx)", failed(what, hr).c_str(), static_cast<unsigned long>(reason));
  }
  _lost = true;
  return false;
}

// ---- its size, its mode ----

bool D3d11Display::resize(int width, int height) {
  if (_lost) return false;
  width = std::max(width, 0), height = std::max(height, 0);
  _whole = true;
  if (width == _w && height == _h) return true;
  _w = width, _h = height;
  if (_w == 0 || _h == 0) return true;  // minimised: nothing is presented until it has a size again
  _ctx->ClearState();                   // nothing may hold on to the buffers
  _rtv.Reset();
  _target.Reset();
  if (_chain) {
    const HRESULT hr = _chain->ResizeBuffers(
        0, UINT(_w), UINT(_h), DXGI_FORMAT_UNKNOWN,
        DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT | (_tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0));
    if (FAILED(hr)) return lose("ResizeBuffers", hr);
  }
  const HRESULT hr = make_target();
  if (FAILED(hr)) return lose("The new size's buffer", hr);
  _next_look = 0;
  return true;
}

void D3d11Display::set_vsync(bool on) {
  if (on == _vsync) return;
  _vsync = on;
  _delay_n = 0;  // they were the other mode's
}

// IsWindowVisible and IsIconic read what the window manager shares with every process: no message to the window's
// thread, which may be standing still.
bool D3d11Display::visible() const {
  if (_w <= 0 || _h <= 0) return false;
  return !_hwnd || (IsWindowVisible(_hwnd) && !IsIconic(_hwnd));
}

// ---- when ----

bool D3d11Display::wait_room(int timeout_ms) {
  if (_lost) return true;  // present() says so
  if (!_hwnd) {
    BOOL done = FALSE;
    const double until = now_s() + timeout_ms / 1e3;
    while (_drawing) {
      const HRESULT hr = _ctx->GetData(_drawn.Get(), &done, sizeof done, 0);
      if (hr != S_FALSE) _drawing = false;
      else if (now_s() >= until) return false;
      else YieldProcessor();
    }
    return true;
  }
  if (_room || !_room_object) return true;
  _room = WaitForSingleObject(_room_object, DWORD(std::max(timeout_ms, 0))) == WAIT_OBJECT_0;
  // A window nobody composes any more gives no room back. It is not to stay dark for that: one present is tried.
  if (!_room && _presented > 0 && now_s() - _presented > kStuckS) return true;
  return _room;
}

// Straight to the screen with Vsync off: always now, the scan takes it from where it is. Else at a refresh, and that is
// where what is new had better come last. (Not where it is not known which of the two it is.)
double D3d11Display::due(double now) {
  if (!_hwnd || _lost) return 0;
  if (_path == Path::Composited) {
    look_at_composition(now);
    return next_present(_composes, now, _presented, _vsync);
  }
  if (_path == Path::Direct && _vsync && now - _scans.at < 1) return next_present(_scans, now, _presented, true);
  return 0;
}

void D3d11Display::look_at_composition(double now) {
  if (now - _composes_from < kTimesS) return;
  _composes_from = now;
  DWM_TIMING_INFO t{};
  t.cbSize = sizeof t;
  _composes = {};
  if (SUCCEEDED(DwmGetCompositionTimingInfo(nullptr, &t)))
    _composes = {qpc_s(static_cast<LONGLONG>(t.qpcVBlank)), qpc_s(static_cast<LONGLONG>(t.qpcRefreshPeriod))};
}

// ---- what is shown ----

void D3d11Display::picture(const uint8_t *rgbx, int width, int height, int y0, int y1) {
  if (_lost || !rgbx || width <= 0 || height <= 0) return;
  const RectI lines{0, y0, width, y1};
  const HRESULT hr = _picture.put(_dev.Get(), _ctx.Get(), rgbx, width, height, size_t(width) * 4, &lines, 1);
  if (FAILED(hr)) lose("The picture's texture", hr);
}

void D3d11Display::layer(std::shared_ptr<const PictureLayer> l) {
  if (l == _layer) return;
  _layer = std::move(l);
  _layer_seen = 0;
}

void D3d11Display::take_layer() {
  if (!_layer) return;
  HRESULT hr = S_OK;
  const int w = _layer->width, h = _layer->height;
  if (!_layer_tex || _layer_tex.width != w || _layer_tex.height != h) _layer_seen = 0;
  _layer->changes(_layer_seen, [&](int lo, int hi, const uint8_t *px) {
    const RectI lines{0, lo, w, hi};
    const size_t stride = size_t(w) * 4;
    // px: line lo. With everything asked for that is line 0, as a new texture needs it.
    if (SUCCEEDED(hr)) hr = _layer_tex.put(_dev.Get(), _ctx.Get(), px - lo * stride, w, h, stride, &lines, 1);
  });
  if (FAILED(hr)) lose("The layer's texture", hr);
}

void D3d11Display::card(const uint8_t *rgbx, int width, int height) {
  if (_lost || !rgbx || width <= 0 || height <= 0) return;
  const HRESULT hr = _card.put(_dev.Get(), _ctx.Get(), rgbx, width, height, size_t(width) * 4, nullptr, -1);
  if (FAILED(hr)) lose("The card's texture", hr);
}

void D3d11Display::ui(const uint8_t *rgba, int width, int height, size_t stride, const RectI *changed, int n) {
  if (_lost || !rgba || width <= 0 || height <= 0) return;
  const HRESULT hr = _ui.put(_dev.Get(), _ctx.Get(), rgba, width, height, stride, changed, n);
  if (FAILED(hr)) lose("The menu's texture", hr);
}

// ---- drawing ----

void D3d11Display::draw(const Composition &c, const std::vector<RectI> &parts) {
  Scene s{};
  const float gain = _picture ? std::clamp(c.gain, 0.f, 1.f) : 0.f;
  const float clip[4] = {float(std::lround(c.clip.x)), float(std::lround(c.clip.y)),
                         float(std::lround(c.clip.x + c.clip.w)), float(std::lround(c.clip.y + c.clip.h))};
  // an image over r: false where it has no pixel
  const auto place = [&](const Texture &t, const Rect &r, float *rect, float *in, float *size, uint32_t &cubic) {
    if (!t || r.w <= 0 || r.h <= 0) return false;
    rect[0] = r.x, rect[1] = r.y, rect[2] = 1 / r.w, rect[3] = 1 / r.h;
    // the pixels whose middle lies in r
    in[0] = std::max(clip[0], std::ceil(r.x - 0.5f)), in[1] = std::max(clip[1], std::ceil(r.y - 0.5f));
    in[2] = std::min(clip[2], std::ceil(r.x + r.w - 0.5f)), in[3] = std::min(clip[3], std::ceil(r.y + r.h - 0.5f));
    size[0] = float(t.width), size[1] = float(t.height);
    cubic = r.w >= size[0] || r.h >= size[1];
    return in[0] < in[2] && in[1] < in[3];
  };
  if (place(_picture, c.picture, s.pic, s.pic_in, s.pic_size, s.pic_cubic))
    s.pic_level = gain * std::clamp(c.bright, 0.f, 1.f);
  if (place(_card, c.card, s.card, s.card_in, s.card_size, s.card_cubic)) s.card_level = 1 - gain;
  s.layer = _layer && _layer_tex;
  s.ui = c.ui && _ui;
  if (const AdjustTerms t = adjust_terms(c.adjust); t.on) {
    for (int r = 0; r < 3; r++)
      for (int k = 0; k < 3; k++) s.adj_r[r][k] = t.m[k * 3 + r];
    s.adj[0] = t.offset, s.adj[1] = t.power, s.adj[2] = t.sharpen, s.adj[3] = 1;
  }
  if (!_scene_set || std::memcmp(&s, &_scene_now, sizeof s) != 0) {
    _ctx->UpdateSubresource(_scene.Get(), 0, nullptr, &s, 0, 0);
    _scene_now = s;
    _scene_set = true;
  }

  // All of it anew each time: a present takes the target off, a resize everything
  const D3D11_VIEWPORT view{0, 0, float(_w), float(_h), 0, 1};
  ID3D11ShaderResourceView *images[] = {_picture.view.Get(), _card.view.Get(), _layer_tex.view.Get(), _ui.view.Get()};
  _ctx->OMSetRenderTargets(1, _rtv.GetAddressOf(), nullptr);
  _ctx->RSSetViewports(1, &view);
  _ctx->RSSetState(_raster.Get());
  _ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  _ctx->VSSetShader(_vs.Get(), nullptr, 0);
  _ctx->PSSetShader(_ps.Get(), nullptr, 0);
  _ctx->PSSetConstantBuffers(0, 1, _scene.GetAddressOf());
  _ctx->PSSetSamplers(0, 1, _sampler.GetAddressOf());
  _ctx->PSSetShaderResources(0, UINT(std::size(images)), images);
  for (const RectI &r : parts) {
    const D3D11_RECT cut{r.x0, r.y0, r.x1, r.y1};
    _ctx->RSSetScissorRects(1, &cut);
    _ctx->Draw(3, 0);
  }
}

Display::Presented D3d11Display::present(const Composition &c, const RectI *changed, int n) {
  using Result = Presented::Result;
  Presented p;
  p.t = now_s();
  if (_hwnd) look(p.t);
  if (!_lost && c.gain > 0) take_layer();
  if (_lost) return p.result = Result::Lost, p;
  if (!visible()) return _whole = true, p.result = Result::Skipped, p;

  const RectI window{0, 0, _w, _h};
  if (_whole) n = -1;
  const std::vector<RectI> parts = n < 0 ? std::vector<RectI>{window} : tidy(changed, n, window);
  if (parts.empty()) return p;  // it is all there already

  if (!_hwnd) {
    draw(c, parts);
    _ctx->End(_drawn.Get());
    _ctx->Flush();
    _drawing = true;
    _whole = false;
    p.t = now_s();
    return p;
  }

  // One that was not waited for (wait_room) takes the room there is: the object would else count one too many from here
  if (!_room && _room_object) _room = WaitForSingleObject(_room_object, 0) == WAIT_OBJECT_0;
  if (!_room && _presented > 0 && p.t - _presented < kStuckS) return _whole = true, p.result = Result::Skipped, p;

  draw(c, parts);
  std::array<RECT, kMaxRects> dirty;
  DXGI_PRESENT_PARAMETERS what{};  // no rectangle named: all of it
  if (n >= 0) {
    for (size_t i = 0; i < parts.size(); i++) dirty[i] = {parts[i].x0, parts[i].y0, parts[i].x1, parts[i].y1};
    what.DirtyRectsCount = UINT(parts.size());
    what.pDirtyRects = dirty.data();
  }
  p.t = now_s();
  const HRESULT hr = _chain->Present1(_vsync ? 1 : 0, !_vsync && _tearing ? DXGI_PRESENT_ALLOW_TEARING : 0, &what);
  _presented = p.t;
  _room = false;
  if (FAILED(hr)) {
    lose("Present1", hr);
    return p.result = Result::Lost, p;
  }
  // The screen is off or locked: nobody sees it
  if (hr == DXGI_STATUS_OCCLUDED) return _whole = true, p.result = Result::Skipped, p;
  _whole = false;
  UINT count = 0;
  if (SUCCEEDED(_chain->GetLastPresentCount(&count))) _handed[count % _handed.size()] = {count, p.t};
  look_at_times(p.t);
  p.expected = expect(p.t, parts);
  return p;
}

// ---- how it reaches the screen ----

void D3d11Display::look(double now) {
  if (now < _next_look) return;
  _next_look = now + kLookS;
  const HMONITOR on = MonitorFromWindow(_hwnd, MONITOR_DEFAULTTONEAREST);
  // IsCurrent: false once a GPU or a monitor came or went. What another mode of the same monitor makes of it is not
  // promised, so that is asked for: these questions take a few microseconds together, a new factory's a millisecond.
  MONITORINFO info{};
  info.cbSize = sizeof info;
  if (on != _monitor.handle || !_factory->IsCurrent() ||
      (GetMonitorInfoW(on, &info) && !EqualRect(&info.rcMonitor, &_monitor.area)) ||
      refresh_of(_monitor.device.data()) != _monitor.hz) {
    ComPtr<IDXGIFactory2> factory;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
      const Monitor m = look_at(factory.Get(), on, nullptr);
      if (m.has_gpu && !same(m.gpu, _made_for)) {
        KP_LOGI("display: the window is on another GPU's monitor now");
        _lost = true;
        return;
      }
      _monitor = m;
      _factory = factory;
      _delay_n = 0;
      _scans = {0, m.hz > 0 ? 1 / m.hz : 0};
    }
  }
  _origin = {0, 0};
  ClientToScreen(_hwnd, &_origin);

  DXGI_FRAME_STATISTICS_MEDIA s{};
  if (!_media || FAILED(_media->GetFrameStatisticsMedia(&s))) return;  // none yet, or they start anew: as it was
  switch (s.CompositionMode) {
    case DXGI_FRAME_PRESENTATION_MODE_OVERLAY: _path = Path::Direct; break;
    case DXGI_FRAME_PRESENTATION_MODE_COMPOSED: _path = Path::Composited; break;
    default: {
      // It does not say. A window that leaves some of the monitor free is direct only by a plane of its own.
      const RECT &m = _monitor.area;
      const bool covers = _origin.x <= m.left && _origin.y <= m.top && _origin.x + _w >= m.right &&
                          _origin.y + _h >= m.bottom;
      _path = !covers && !_monitor.window_planes ? Path::Composited : Path::Unknown;
    }
  }
}

void D3d11Display::look_at_times(double now) {
  if (now < _next_times) return;
  _next_times = now + kTimesS;
  DXGI_FRAME_STATISTICS s{};
  if (FAILED(_chain->GetFrameStatistics(&s)) || !s.SyncQPCTime.QuadPart) return;
  _scans.at = qpc_s(s.SyncQPCTime.QuadPart);
  const Handed &h = _handed[s.PresentCount % _handed.size()];
  if (!s.PresentCount || h.count != s.PresentCount || s.PresentCount == _delay_of) return;
  _delay_of = s.PresentCount;
  // The present it names may be newer than the refresh it gives (MEASURED with Vsync on, 60 presents a second to 240
  // refreshes: handed over 12 ms after it, nearly every time). The refresh then showed the last one from before it.
  double delay = _scans.at - h.t;
  for (UINT back = 1; delay <= 0 && back < 4 && back < s.PresentCount; back++) {
    const Handed &before = _handed[(s.PresentCount - back) % _handed.size()];
    if (before.count == s.PresentCount - back) delay = _scans.at - before.t;
  }
  if (delay > 0) _delays[_delay_n++ % _delays.size()] = delay;
}

// When the middle of what a present at t brought is lit: where the scan was then (counted on from the last refresh DXGI
// told of), or, for one that waits for a refresh, how long the latest ones waited.
double D3d11Display::expect(double t, const std::vector<RectI> &parts) const {
  const int monitor_h = _monitor.area.bottom - _monitor.area.top;
  if (_scans.period <= 0 || monitor_h <= 0) return 0;
  RectI all = parts.front();
  for (const RectI &r : parts) all = all.with(r);
  const double row = std::clamp((_origin.y + (all.y0 + all.y1) * 0.5 - _monitor.area.top) / monitor_h, 0., 1.);
  if (_path == Path::Direct && !_vsync && _tearing)
    return _scans.known() && t - _scans.at < 1 ? scan_at(_scans, t, row) : t + _scans.period / 2;
  const size_t n = std::min(_delay_n, _delays.size());
  if (n < 3) return 0;
  auto d = _delays;
  const auto middle = d.begin() + static_cast<std::ptrdiff_t>(n / 2);
  std::nth_element(d.begin(), middle, d.begin() + static_cast<std::ptrdiff_t>(n));
  return t + *middle + row * _scans.period;
}

// ---- for the tests ----

bool D3d11Display::read_back(std::vector<uint8_t> &rgbx, int &width, int &height) {
  if (_lost || !_target) return false;
  ComPtr<ID3D11Texture2D> from = _target;
  // what was presented last is the last of the buffers now, the one to draw into the first
  if (_chain && FAILED(_chain->GetBuffer(kBuffers - 1, IID_PPV_ARGS(from.ReleaseAndGetAddressOf())))) return false;
  D3D11_TEXTURE2D_DESC d{};
  from->GetDesc(&d);
  d.Usage = D3D11_USAGE_STAGING;
  d.BindFlags = 0;
  d.MiscFlags = 0;
  d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ComPtr<ID3D11Texture2D> copy;
  if (FAILED(_dev->CreateTexture2D(&d, nullptr, &copy))) return false;
  _ctx->CopyResource(copy.Get(), from.Get());
  D3D11_MAPPED_SUBRESOURCE m{};
  if (FAILED(_ctx->Map(copy.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
  width = int(d.Width), height = int(d.Height);
  rgbx.resize(size_t(width) * height * 4);
  for (int y = 0; y < height; y++) {
    const uint8_t *s = static_cast<const uint8_t *>(m.pData) + size_t(y) * m.RowPitch;
    uint8_t *t = rgbx.data() + size_t(y) * width * 4;
    for (int x = 0; x < width; x++, s += 4, t += 4) t[0] = s[2], t[1] = s[1], t[2] = s[0], t[3] = 255;
  }
  _ctx->Unmap(copy.Get(), 0);
  return true;
}

}  // namespace

std::unique_ptr<Display> make_display(const NativeWindow &w, int width, int height, bool vsync, std::string &why) {
  if (w.kind != NativeWindow::Kind::Win32 && w.kind != NativeWindow::Kind::Offscreen) {
    why = "Not a window of this system";
    return nullptr;
  }
  auto d = std::make_unique<D3d11Display>();
  if (!d->open(w, width, height, vsync, why)) return nullptr;
  return d;
}

}  // namespace kp::desk
