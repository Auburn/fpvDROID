// fpvDROID desktop: what the menu's own code shares behind host.h: the frame being built, and what lasts from one to the
// next. For ui/'s widgets; the pages have widgets.h and dialogs.h.
#pragma once
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "dsp/still.h"
#include "host.h"
#include "imgui.h"
#include "raster.h"

namespace kp::desk {

struct DialogState;  // dialogs.cpp

struct Core {
  Core();
  ~Core();

  // ---- the frame ----
  ImGuiContext *im = nullptr;
  ImFont *regular = nullptr, *medium = nullptr;
  Raster raster;
  UiHost::Frame out;
  float scale = 1;
  double now = 0;
  int number = 0;  // of the frame
  static constexpr double kNever = std::numeric_limits<double>::infinity();
  double next = 0;  // UiHost::wanted_at
  void want(double at) { next = std::min(next, at); }
  int settle = 0;   // ImGui works some things out a frame late (what is under the pointer, where the keyboard went)
  bool fresh_input = true;

  // ---- things that move: each by its ID, from where it was when its aim last changed ----
  struct Motion {
    float from = 0, to = 0;
    double since = 0;
    int seen = 0;  // the last frame it was asked for
  };
  std::unordered_map<ImGuiID, Motion> motions;
  // Where the thing is now on its way to `to`, there in `ms`, quick at first. Not seen in the frame before: there at once.
  float move(ImGuiID id, float to, float ms);

  // ---- the stills that are drawn: each ImGui's texture from the first frame it is in until one that is without it ----
  struct Picture {
    std::shared_ptr<const Still> of;
    std::unique_ptr<ImTextureData> texture;
    int seen = 0;  // the last frame it was in
  };
  std::vector<Picture> pictures;
  int pictures_made = 0;
  ImTextureData &texture(const std::shared_ptr<const Still> &still);
  void drop_pictures();  // those that the frame just drawn is without

  // ---- the pointer ----
  bool pointer_in = false;          // on the menu, or dragging something of it
  bool pointer_known = false;       // in the window, at x, y
  float x = 0, y = 0;
  int held_menu = 0, held_app = 0;  // buttons down (a bit each) that went down on the menu; ... on the picture
  std::vector<RectI> places;        // where the menu's windows were in the last frame
  ImGuiID rests_on = 0;             // the control under the pointer
  double rests_since = 0;           // ... since when, with no page scrolled meanwhile (kNever: it was pressed there)
  int rest_seen = 0;                // ... and in which frame it last was
  bool wheel_used = false;          // a control took the wheel: the page does not scroll
  ImGuiID wheel_on = 0;             // the slider the wheel turns: pressed last, and not left since
  ImGuiID last = 0;                 // the control drawn last, and its place: what a tooltip is about
  RectI last_at;
  std::unordered_map<ImGuiID, bool> keys_held;  // (keys whose going down the menu took)
  int mods = 0;                                 // KeyMods, as ImGui was last told of them

  // ---- what lasts for a control ----
  struct Scroll {
    float at = 0, to = 0;
    int seen = 0;
  };
  std::unordered_map<ImGuiID, Scroll> scrolls;
  std::unordered_map<ImGuiID, double> late;  // sliders moved by the wheel or the keys: when that counts as let go
  ImGuiID slider_held = 0, slider_reset = 0;  // the one being dragged; ... that was double-clicked, until the button is up
  bool slider_dragged = false;
  float scroll_from = 0, edge_from = 0;  // where a page was as its handle was taken; how wide the menu

  // For tests and screenshots, which look for a control by its id and press it there: all of the last frame's.
  struct Control {
    std::string id;
    ImGuiID item = 0;
    float x = 0, y = 0, w = 0, h = 0;
    bool enabled = true, keyboard = true;
  };
  std::vector<Control> *controls = nullptr;

  std::string tip;  // what the tooltip says, and of what
  RectI tip_at;

  std::unique_ptr<DialogState> dialog;
  std::function<std::string()> clip_get;
  std::function<void(const std::string &)> clip_set;
  std::string clip_text;
};

// What comes up by itself may do so just under a press that is meant for what was there: for so long the buttons in it
// that cannot be undone do nothing.
constexpr double kNewS = 0.7;

Core &core();  // of the host whose frame is being built, or that was used last
void set_core(Core *c);

// dialogs.cpp: drawn over everything else, at the end of a frame
void draw_dialogs(Core &c);
void draw_notices(Core &c);
void draw_tooltip(Core &c);
bool dialog_open(const Core &c);
void close_dialog(Core &c);
bool dialog_covers(const Core &c, float x, float y);  // where a click is the dialog's, or closes it

}  // namespace kp::desk
