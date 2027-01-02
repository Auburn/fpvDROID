#include "host.h"

#include <algorithm>
#include <cmath>

#include "core.h"
#include "fonts.h"
#include "imgui_internal.h"  // the windows' places, the queue of input, the caret's blinking: ImGui is pinned (deps.cmake)
#include "skin.h"

namespace kp::desk {
namespace {

Core *g_core = nullptr;
constexpr double kShortest = 1 / 240.;  // between two frames: a mouse may report a thousand times a second

ImGuiKey im_key(Key k) {
  switch (k) {
    case Key::Tab: return ImGuiKey_Tab;
    case Key::Left: return ImGuiKey_LeftArrow;
    case Key::Right: return ImGuiKey_RightArrow;
    case Key::Up: return ImGuiKey_UpArrow;
    case Key::Down: return ImGuiKey_DownArrow;
    case Key::PageUp: return ImGuiKey_PageUp;
    case Key::PageDown: return ImGuiKey_PageDown;
    case Key::Home: return ImGuiKey_Home;
    case Key::End: return ImGuiKey_End;
    case Key::Delete: return ImGuiKey_Delete;
    case Key::Backspace: return ImGuiKey_Backspace;
    case Key::Space: return ImGuiKey_Space;
    case Key::Enter: return ImGuiKey_Enter;
    case Key::Escape: return ImGuiKey_Escape;
    case Key::A: return ImGuiKey_A;
    case Key::C: return ImGuiKey_C;
    case Key::V: return ImGuiKey_V;
    case Key::X: return ImGuiKey_X;
    case Key::Y: return ImGuiKey_Y;
    case Key::Z: return ImGuiKey_Z;
    case Key::Other: break;
  }
  return ImGuiKey_None;
}

void set_style(float scale) {
  ImGuiStyle &s = ImGui::GetStyle();
  s = ImGuiStyle();
  // the widgets place and paint themselves: ImGui's own windows have neither edges nor colours nor gaps
  s.WindowPadding = s.ItemSpacing = s.ItemInnerSpacing = s.FramePadding = {0, 0};
  s.WindowBorderSize = s.ChildBorderSize = s.PopupBorderSize = s.FrameBorderSize = 0;
  s.WindowMinSize = {1, 1};
  s.DisabledAlpha = 1;
  s.AntiAliasedLineEnds = true;
  s.CircleTessellationMaxError = 0.15f;
  for (ImVec4 &c : s.Colors) c = {0, 0, 0, 0};
  s.Colors[ImGuiCol_Text] = s.Colors[ImGuiCol_InputTextCursor] = ImGui::ColorConvertU32ToFloat4(skin::kText);
  s.Colors[ImGuiCol_TextSelectedBg] = ImGui::ColorConvertU32ToFloat4(skin::alpha(skin::kAccent, 90));
  ImGui::GetIO().MouseDragThreshold = 5 * scale;
}

}  // namespace

Core &core() { return *g_core; }
void set_core(Core *c) {
  g_core = c;
  if (c) ImGui::SetCurrentContext(c->im);
}

float Core::move(ImGuiID id, float to, float ms) {
  const auto [it, made] = motions.try_emplace(id);
  Motion &m = it->second;
  const auto place = [&] {
    const double t = (now - m.since) * 1000 / ms;
    // as Android's DecelerateInterpolator(1.6)
    return t >= 1 ? m.to : m.from + (m.to - m.from) * static_cast<float>(1 - std::pow(1 - std::max(t, 0.), 3.2));
  };
  if (made || m.seen < number - 1) {
    m = {to, to, now - 1e3, number};
    return to;
  }
  m.seen = number;
  if (m.to != to) {
    m.from = place();
    m.to = to;
    m.since = now;
  }
  const float at = place();
  if (at != m.to) want(now);
  return at;
}

ImTextureData &Core::texture(const std::shared_ptr<const Still> &still) {
  for (Picture &p : pictures)
    if (p.of == still) return p.seen = number, *p.texture;
  auto t = std::make_unique<ImTextureData>();
  t->Create(ImTextureFormat_RGBA32, kStillWidth, static_cast<int>(still->size() / (4 * kStillWidth)));
  t->UniqueID = (1 << 20) + pictures_made++;  // (the raster tells textures apart by it: clear of the glyphs', from 0 up)
  std::copy(still->begin(), still->end(), t->Pixels);
  ImGui::RegisterUserTexture(t.get());
  return *pictures.emplace_back(Picture{still, std::move(t), number}).texture;
}

void Core::drop_pictures() {
  std::erase_if(pictures, [&](const Picture &p) {
    if (p.seen == number) return false;
    ImGui::UnregisterUserTexture(p.texture.get());
    return true;
  });
}

UiHost::UiHost() : _c(std::make_unique<Core>()) {
  Core &c = *_c;
  c.im = ImGui::CreateContext();
  set_core(&c);
  ImGuiIO &io = ImGui::GetIO();
  io.IniFilename = io.LogFilename = nullptr;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
  c.im->ConfigNavWindowingKeyNext = c.im->ConfigNavWindowingKeyPrev = 0;  // (Ctrl+Tab: ImGui's own list of its windows)
#ifdef NDEBUG
  io.ConfigDebugHighlightIdConflicts = false;  // a message for whoever writes the pages, not for who uses them
#endif
  io.Fonts->TexDesiredFormat = ImTextureFormat_Alpha8;
  io.Fonts->Flags |= ImFontAtlasFlags_NoMouseCursors;
  ImFontConfig font;
  font.FontDataOwnedByAtlas = false;
  font.OversampleH =
      4;  // a letter begins anywhere between two pixels: read from this fine a copy, it stays sharp there
  // any size is made as it is first asked for, any of the font's signs too
  c.regular = io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char *>(kInterRegular),
                                             static_cast<int>(kInterRegularBytes), 0, &font);
  c.medium = io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char *>(kInterMedium),
                                            static_cast<int>(kInterMediumBytes), 0, &font);
  set_style(1);
  ImGuiPlatformIO &pio = ImGui::GetPlatformIO();
  pio.Platform_ClipboardUserData = &c;
  pio.Platform_GetClipboardTextFn = [](ImGuiContext *) -> const char * {
    Core *c = static_cast<Core *>(ImGui::GetPlatformIO().Platform_ClipboardUserData);
    if (c->clip_get) c->clip_text = c->clip_get();
    return c->clip_text.c_str();
  };
  pio.Platform_SetClipboardTextFn = [](ImGuiContext *, const char *text) {
    Core *c = static_cast<Core *>(ImGui::GetPlatformIO().Platform_ClipboardUserData);
    c->clip_text = text;
    if (c->clip_set) c->clip_set(c->clip_text);
  };
}

UiHost::~UiHost() {
  Core &c = *_c;
  ImGui::SetCurrentContext(c.im);
  for (ImTextureData *t : ImGui::GetPlatformIO().Textures) {
    t->SetTexID(ImTextureID_Invalid);
    t->SetStatus(ImTextureStatus_Destroyed);
  }
  ImGui::DestroyContext(c.im);
  if (g_core == &c) set_core(nullptr);
}

const UiHost::Frame &UiHost::frame(int width, int height, float scale, double now, const std::function<void()> &build) {
  Core &c = *_c;
  set_core(&c);
  c.out.changed.clear();
  if (width <= 0 || height <= 0) {  // a window that is put away: nothing to build it for
    c.next = Core::kNever;
    return c.out;
  }
  ImGuiIO &io = ImGui::GetIO();
  if (scale != c.scale || c.number == 0) set_style(scale);
  c.scale = scale;
  io.DisplaySize = {static_cast<float>(width), static_cast<float>(height)};
  // the true time since the last frame, however long ago: a double click is told by it
  io.DeltaTime = c.number ? static_cast<float>(std::max(now - c.now, 1e-4)) : 1 / 60.f;
  c.now = now;
  c.number++;
  c.next = Core::kNever;
  c.wheel_used = false;
  c.tip.clear();
  if (c.controls) c.controls->clear();
  const bool input = c.fresh_input;
  c.fresh_input = false;

  ImGui::NewFrame();
  const bool more_input = c.im->InputEventsQueue.Size > 0;  // (a press and its release come in frames of their own)
  build();
  draw_dialogs(c);
  draw_notices(c);
  draw_tooltip(c);
  ImGui::Render();

  c.out.changed = c.raster.draw(*ImGui::GetDrawData(), width, height);
  c.out.rgba = c.raster.pixels();
  c.out.width = width;
  c.out.height = height;
  c.out.stride = c.raster.stride();
  c.drop_pictures();

  c.places.clear();
  for (const ImGuiWindow *w : c.im->Windows) {
    if (!w->Active || w->Hidden || (w->Flags & (ImGuiWindowFlags_ChildWindow | ImGuiWindowFlags_NoMouseInputs)))
      continue;
    const ImRect &r = w->OuterRectClipped;
    c.places.push_back({static_cast<int>(r.Min.x), static_cast<int>(r.Min.y), static_cast<int>(std::ceil(r.Max.x)),
                        static_cast<int>(std::ceil(r.Max.y))});
  }
  // the menu may have come under a pointer that rests, or have gone from under it: no event of the window's says so
  if (c.pointer_known && (c.held_menu || (!c.held_app && over(c.x, c.y))) != c.pointer_in) mouse_moved(c.x, c.y);

  c.settle = input || more_input ? 2 : std::max(c.settle - 1, 0);
  if (c.settle || more_input) c.want(now);
  if (c.held_menu || !c.keys_held.empty()) c.want(now + 1 / 60.);  // (a key held down repeats by ImGui's clock)
  if (io.WantTextInput) {
    const float at = std::fmod(std::max(c.im->InputTextState.CursorAnim, 0.f), 1.2f);  // its caret: 0.8 s on, 0.4 s off
    c.want(now + (at < 0.8f ? 0.8f - at : 1.2f - at) + 0.01);
  }
  if (c.motions.size() > 2000)  // (a found signal's chip has its own, and signals come and go)
    std::erase_if(c.motions, [&](const auto &m) { return m.second.seen < c.number - 1; });
  return c.out;
}

double UiHost::wanted_at() const {
  const Core &c = *_c;
  if (c.number == 0) return 0;
  return std::max(c.fresh_input ? 0 : c.next, c.now + kShortest);
}

// ------------------------------------------------------------------------------------------------ input
bool UiHost::over(float x, float y) const {
  if (dialog_covers(*_c, x, y)) return true;
  for (const RectI &r : _c->places)
    if (x >= r.x0 && x < r.x1 && y >= r.y0 && y < r.y1) return true;
  return false;
}

bool UiHost::pointer_inside() const { return _c->pointer_in; }

bool UiHost::mouse_moved(float x, float y) {
  Core &c = *_c;
  set_core(&c);
  const bool ours = c.held_menu || (!c.held_app && over(x, y));
  if (ours || c.pointer_in) {  // (moving about over the picture costs the menu nothing)
    ImGui::GetIO().AddMousePosEvent(ours ? x : -FLT_MAX, ours ? y : -FLT_MAX);
    c.fresh_input = true;
  }
  c.pointer_in = ours;
  c.pointer_known = true;
  c.x = x;
  c.y = y;
  return ours;
}

void UiHost::mouse_left() {
  Core &c = *_c;
  set_core(&c);
  if (c.held_menu) return;  // (a drag goes on outside the window)
  c.pointer_known = false;
  if (!c.pointer_in) return;
  ImGui::GetIO().AddMousePosEvent(-FLT_MAX, -FLT_MAX);
  c.pointer_in = false;
  c.fresh_input = true;
}

bool UiHost::mouse_button(int button, bool down, float x, float y) {
  Core &c = *_c;
  if (button < 0 || button > 2) return false;
  const int bit = 1 << button;
  const bool ours_before = mouse_moved(x, y);
  bool ours;
  if (down) {
    ours = ours_before;
    (ours ? c.held_menu : c.held_app) |= bit;
  } else {
    ours = (c.held_menu & bit) != 0;
    c.held_menu &= ~bit;
    c.held_app &= ~bit;
  }
  if (ours) {
    ImGui::GetIO().AddMouseButtonEvent(button, down);
    c.fresh_input = true;
  }
  return ours;
}

bool UiHost::wheel(float dx, float dy) {
  Core &c = *_c;
  set_core(&c);
  if (!c.pointer_in) return false;
  ImGui::GetIO().AddMouseWheelEvent(dx, dy);
  c.fresh_input = true;
  return true;
}

bool UiHost::key(Key k, bool down, int mods) {
  Core &c = *_c;
  set_core(&c);
  ImGuiIO &io = ImGui::GetIO();
  const ImGuiKey to = im_key(k);
  // whoever has the key: a Ctrl let go of after its A, or with the menu closed, would else count as held in a field, which
  // takes no letters then
  if (mods != c.mods) {
    c.mods = mods;
    io.AddKeyEvent(ImGuiMod_Ctrl, (mods & kCtrl) != 0);
    io.AddKeyEvent(ImGuiMod_Shift, (mods & kShift) != 0);
    io.AddKeyEvent(ImGuiMod_Alt, (mods & kAlt) != 0);
    io.AddKeyEvent(ImGuiMod_Super, (mods & kSuper) != 0);
  }
  const auto send = [&] {
    if (to != ImGuiKey_None) io.AddKeyEvent(to, down);
    c.fresh_input = true;
  };
  if (!down) {
    if (!c.keys_held.erase(to)) return false;
    send();
    return true;
  }
  if (c.keys_held.count(to)) return true;  // the system's repeat of one it has
  bool ours = io.WantTextInput || dialog_open();
  if (to == ImGuiKey_None) return ours && !(mods & (kCtrl | kAlt | kSuper));  // a letter: it comes as text
  if (!ours && !(mods & (kCtrl | kAlt | kSuper)))
    ours =
        k == Key::Tab ? !c.places.empty() : io.NavVisible && (k < Key::Delete || (k >= Key::Space && k <= Key::Escape));
  if (!ours) return false;
  c.keys_held[to] = true;
  send();
  return true;
}

bool UiHost::text(const char *utf8) {
  Core &c = *_c;
  set_core(&c);
  if (!ImGui::GetIO().WantTextInput) return false;
  ImGui::GetIO().AddInputCharactersUTF8(utf8);
  c.fresh_input = true;
  return true;
}

void UiHost::focus(bool on) {
  Core &c = *_c;
  set_core(&c);
  ImGui::GetIO().AddFocusEvent(on);
  if (!on) {
    for (int b = 0; b < 3; b++)
      if (c.held_menu & 1 << b) ImGui::GetIO().AddMouseButtonEvent(b, false);
    c.held_menu = c.held_app = 0;
    c.keys_held.clear();
    c.mods = 0;  // (ImGui forgets its keys with the focus)
  }
  c.fresh_input = true;
}

void UiHost::leave_keyboard() {
  set_core(_c.get());
  ImGui::SetNavCursorVisible(false);
  _c->fresh_input = true;
}

UiHost::Cursor UiHost::cursor() const {
  set_core(_c.get());
  switch (ImGui::GetMouseCursor()) {
    case ImGuiMouseCursor_TextInput: return Cursor::Text;
    case ImGuiMouseCursor_Hand: return Cursor::Hand;
    case ImGuiMouseCursor_ResizeEW: return Cursor::ResizeAcross;
    default: return Cursor::Arrow;
  }
}

bool UiHost::wants_text() const { return _c->im->IO.WantTextInput; }

RectI UiHost::text_place() const {
  const ImGuiPlatformImeData &d = _c->im->PlatformImeData;
  const int x = static_cast<int>(d.InputPos.x), y = static_cast<int>(d.InputPos.y);
  return {x, y, x + 1, y + static_cast<int>(d.InputLineHeight)};
}

void UiHost::set_clipboard(std::function<std::string()> get, std::function<void(const std::string &)> set) {
  _c->clip_get = std::move(get);
  _c->clip_set = std::move(set);
}

bool UiHost::dialog_open() const { return kp::desk::dialog_open(*_c); }
void UiHost::close_dialog() {
  kp::desk::close_dialog(*_c);
  _c->fresh_input = true;
}
void UiHost::redraw_all() { _c->raster.forget(); }

}  // namespace kp::desk
