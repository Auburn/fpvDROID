#include "dialogs.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "core.h"
#include "imgui_internal.h"

namespace kp::desk {

using namespace ui;

struct DialogState {
  enum class Kind { None, Choice, Number, Confirm } kind = Kind::None;
  int serial = 0;       // of the dialog that is open: each is a popup of its own to ImGui
  bool opened = false;  // ImGui has been told of it
  bool closing = false;
  double since = 0;     // ... at this time
  Box place, box;       // where dialogs go (empty: the window); the one that is open
  float notices_over = INFINITY;  // where notices end, if that is over the place's foot
  std::string cancel, save;

  std::string title;
  std::vector<std::string> labels;
  int chosen = -1;
  std::function<void(int)> picked;

  NumberQuestion number;
  char typed[48] = "";
  std::string wrong;
  bool take_keyboard = false;

  std::string message, yes;
  std::function<void()> on_yes, on_no;
  bool danger = false;

  struct Notice {
    std::string words;
    double seconds, since;  // (since: 0 until it is first shown)
  };
  std::vector<Notice> notices;

  Box whole() const {
    const ImVec2 all = ImGui::GetIO().DisplaySize;
    return place.w > 0 && place.h > 0 ? place : Box{0, 0, all.x, all.y};
  }
  void open(Kind k, std::string words) {
    kind = k;
    title = std::move(words);
    serial++;
    opened = closing = false;
    wrong.clear();
    core().fresh_input = true;
  }
};

Core::Core() : dialog(std::make_unique<DialogState>()) {}
Core::~Core() = default;

bool dialog_open(const Core &c) { return c.dialog->kind != DialogState::Kind::None; }
void close_dialog(Core &c) {
  if (dialog_open(c)) c.dialog->closing = true;
}
bool dialog_covers(const Core &c, float x, float y) {
  const DialogState &d = *c.dialog;
  if (!dialog_open(c)) return false;
  // (before its first frame it has no place yet: the menu's is taken all the same)
  return d.box.has(x, y) || (d.place.w > 0 ? d.place.has(x, y) : true);
}

namespace {
constexpr Type kHeading{16.5f, true}, kMessage{13.5f}, kEntry{16};
constexpr float kPad = 22, kRow = 42, kButtons = 38;

int digits(ImGuiInputTextCallbackData *d) {
  if (d->EventChar >= '0' && d->EventChar <= '9') return 0;
  if (*static_cast<const bool *>(d->UserData) && (d->EventChar == '.' || d->EventChar == ',')) {
    d->EventChar = '.';
    return 0;
  }
  return 1;
}

// The buttons at the foot, from the right: the answer, Cancel; and one of its own kind at the left.
struct Foot {
  Box at;
  float right;
  explicit Foot(const Box &inside)
      : at{inside.x, inside.bottom() - dp(kButtons), inside.w, dp(kButtons)}, right(at.right()) {}
  bool button(std::string_view id, const std::string &words, Look look, bool red = false, bool enabled = true) {
    const float w = pill_width(words);
    const Box b{right - w, at.y, w, at.h};
    right = b.x - dp(8);
    if (!red) return pill(id, b, words, enabled, look);
    const Touch t = touch(id, b, enabled);
    const Colour ground = skin::mix(skin::kError, skin::white(255), t.hovered ? 0.18f : 0);
    fill(b, b.h, enabled ? ground : skin::faded(ground, skin::kDimmed));
    text(b, words, kButton, enabled ? skin::kOnLight : skin::alpha(skin::kOnLight, 150), Align::Middle);
    if (t.focused) focus_ring(b, b.h);
    return t.clicked;
  }
};
}  // namespace

void draw_dialogs(Core &c) {
  DialogState &d = *c.dialog;
  using Kind = DialogState::Kind;
  if (d.kind == Kind::None) return;
  char id[32];
  std::snprintf(id, sizeof id, "##dialog%d", d.serial);
  if (!d.opened) {  // (in the place of one that is still open, if it asked this)
    ImGui::OpenPopup(id);
    d.opened = d.take_keyboard = true;
    d.since = c.now;
  }

  // how large it will be
  const Box all = d.whole();
  const float pad = dp(kPad), w = std::min(dp(d.kind == Kind::Choice ? 340 : 360), all.w - 2 * dp(16)),
              inside_w = w - 2 * pad;
  const float title_h = wrapped_height(d.title, kHeading, inside_w, 2), foot_h = dp(18) + dp(kButtons);
  const float error_h = d.wrong.empty() ? 0 : dp(8) + wrapped_height(d.wrong, kDetail, inside_w);
  float body = 0;
  if (d.kind == Kind::Choice) body = dp(kRow) * static_cast<float>(d.labels.size());
  else if (d.kind == Kind::Number) body = line_height(kDetail) + dp(6) + dp(44) + error_h;
  else body = wrapped_height(d.message, kMessage, inside_w, 3);
  const float rest = 2 * pad + title_h + dp(14) + foot_h;
  body = std::min(body, std::max(all.h - 2 * dp(16) - rest, dp(kRow)));
  d.box = all.middle(w, std::round(rest + body));

  const float shown = c.move(ImGui::GetID(id), d.closing ? 0.f : 1.f, 120);
  ImGui::SetNextWindowPos({d.box.x, d.box.y});
  ImGui::SetNextWindowSize({d.box.w, d.box.h});
  std::function<void()> then;  // the answer: once the popup is out of the way, as it may well ask the next thing
  if (ImGui::BeginPopupModal(id, nullptr,
                             ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground |
                                 ImGuiWindowFlags_NoScrollWithMouse)) {
    ImDrawList *const list = ImGui::GetWindowDrawList();
    list->PushClipRect({all.x, all.y}, {all.right(), all.bottom()});
    fill(all, 0, skin::rgba(0, 0, 0, static_cast<int>(150 * shown)));
    list->PopClipRect();
    fill(d.box, skin::kDialogRadius, skin::rgba(32, 35, 40));
    outline(d.box, skin::kDialogRadius, skin::white(36));

    const Box inside = d.box.in(pad);
    wrapped(inside.x, inside.y, inside.w, d.title, kHeading, skin::kText, 2);
    const Box middle{inside.x, inside.y + title_h + dp(14), inside.w, body};
    Foot foot(inside);
    // Enter says yes where the keyboard is on no button yet (else it presses that one)
    const bool enter =
        ImGui::IsKeyPressed(ImGuiKey_Enter, ImGuiInputFlags_None, ImGuiKeyOwner_Any) && !ImGui::GetIO().NavVisible;
    if (d.kind == Kind::Choice) {
      const Box at{d.box.x + dp(8), middle.y, d.box.w - 2 * dp(8), middle.h};
      Page rows("rows", at, 0, 0, skin::rgba(32, 35, 40));
      for (size_t i = 0; i < d.labels.size(); i++) {
        ImGui::PushID(static_cast<int>(i));
        const Box row = rows.take(kRow);
        const Touch t = touch("row", row);
        const bool on = static_cast<int>(i) == d.chosen;
        if (on || (i == 0 && d.chosen < 0)) ImGui::SetItemDefaultFocus();
        if (t.hovered || t.pressed) fill(row, 10, skin::white(t.pressed ? 30 : 16));
        const float r = dp(9), cx = row.x + dp(14) + r, cy = std::round(row.cy());
        ring(cx, cy, 18, on ? skin::kAccent : skin::white(120), 1.6f);
        if (on) dot(cx, cy, 9, skin::kAccent);
        text(row.from(2 * r + dp(26)).upto(dp(10)), d.labels[i], {14}, skin::kText);
        if (t.focused) focus_ring(row.in(dp(4)), 8);
        if (t.clicked) {
          d.closing = true;
          then = [f = d.picked, i] {
            if (f) f(static_cast<int>(i));
          };
        }
        ImGui::PopID();
      }
    } else if (d.kind == Kind::Number) {
      text({middle.x, middle.y, middle.w, line_height(kDetail)}, d.number.field, kDetail, skin::kText2);
      const Box field{middle.x, middle.y + line_height(kDetail) + dp(6), middle.w, dp(44)};
      ImGui::SetCursorScreenPos({field.x, field.y});
      ImGui::PushFont(c.regular, line_height(kEntry));
      ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(dp(14), std::floor((field.h - line_height(kEntry)) / 2)));
      ImGui::SetNextItemWidth(field.w);
      if (d.take_keyboard) ImGui::SetKeyboardFocusHere();
      list->AddRectFilled({field.x, field.y}, {field.right(), field.bottom()}, skin::kFill, dp(12));
      const bool entered = ImGui::InputText(
          "##typed", d.typed, sizeof d.typed,
          ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackCharFilter, digits, &d.number.decimal);
      const bool typing = ImGui::IsItemActive();
      ImGui::PopStyleVar();
      ImGui::PopFont();
      outline(field, 12,
              !d.wrong.empty() ? skin::kError
              : typing         ? skin::kAccent
                               : skin::kStroke,
              typing || !d.wrong.empty() ? 1.6f : 1);
      if (!d.wrong.empty()) wrapped(middle.x, field.bottom() + dp(8), middle.w, d.wrong, kDetail, skin::kError);
      if (foot.button("save", d.save, Look::Strong) || entered) {
        const int asked = d.serial;
        const std::string wrong = d.number.save ? d.number.save(d.typed) : std::string();
        if (d.serial == asked) {  // (else it has asked the next thing, and this one is gone already)
          d.wrong = wrong;
          d.closing |= wrong.empty();
          if (!wrong.empty()) d.take_keyboard = true;
          c.want(c.now);
        }
      } else {
        d.take_keyboard = false;
      }
      if (!d.number.other.empty()) {
        const Box other{foot.at.x, foot.at.y, text_width(d.number.other, kPicker) + dp(16), foot.at.h};
        if (text_button("other", {other.x - dp(8), other.y, other.w, other.h}, d.number.other)) {
          d.closing = true;
          then = d.number.on_other;
        }
      }
    } else {
      wrapped(middle.x, middle.y, middle.w, d.message, kMessage, skin::kText2, 3);
      const bool settled = !d.danger || c.now >= d.since + kNewS;
      if (!settled) c.want(d.since + kNewS);
      if (foot.button("yes", d.yes, Look::Strong, d.danger, settled) || (enter && !d.danger)) {
        d.closing = true;
        then = d.on_yes;
      }
    }
    const auto no = [&] {
      d.closing = true;
      if (d.kind == Kind::Confirm) then = d.on_no;
    };
    if (foot.button("cancel", d.cancel, Look::Quiet)) no();
    if (d.kind == Kind::Confirm && d.danger)
      ImGui::SetItemDefaultFocus();  // (Enter, pressed once too often, deletes nothing)
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, ImGuiInputFlags_None, ImGuiKeyOwner_Any)) no();
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
        !d.box.has(ImGui::GetIO().MousePos.x, ImGui::GetIO().MousePos.y))
      no();
    if (d.closing) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
  }
  if (d.closing) {
    d.kind = Kind::None;
    d.box = {};
    c.want(c.now);
    if (then) then();
  }
}

void draw_notices(Core &c) {
  DialogState &d = *c.dialog;
  constexpr double kIn = 0.16, kOut = 0.3;
  std::erase_if(d.notices,
                [&](const DialogState::Notice &n) { return n.since > 0 && c.now >= n.since + n.seconds + kOut; });
  if (d.notices.empty()) return;
  ImDrawList *const on = ImGui::GetForegroundDrawList();
  const Box all = d.whole();
  float foot = std::min(all.bottom(), d.notices_over) - dp(18);
  for (size_t i = d.notices.size(); i-- > 0;) {
    DialogState::Notice &n = d.notices[i];
    if (n.since == 0) n.since = c.now;
    const double age = c.now - n.since, left = n.seconds + kOut - age;
    const float shown = static_cast<float>(std::clamp(std::min(age / kIn, left / kOut), 0., 1.));
    c.want(shown < 1 ? c.now : n.since + n.seconds);
    const float most = std::min(all.w - 2 * dp(16), dp(420)) - 2 * dp(16);
    const float w = std::min(std::ceil(text_width(n.words, kMessage)), most),
                h = wrapped_height(n.words, kMessage, most);
    const Box box{std::round(all.cx() - w / 2 - dp(16)), std::round(foot - h - 2 * dp(10)), w + 2 * dp(16),
                  h + 2 * dp(10)};
    fill(box, 14, skin::faded(skin::rgba(50, 54, 60, 246), shown), on);
    outline(box, 14, skin::faded(skin::white(40), shown), 1, on);
    wrapped(box.x + dp(16), box.y + dp(10), most, n.words, kMessage, skin::faded(skin::kText, shown), 2, on);
    foot = box.y - dp(8);
  }
}

void draw_tooltip(Core &c) {
  if (c.tip.empty()) return;
  ImDrawList *const on = ImGui::GetForegroundDrawList();
  constexpr Type kTip{12.5f};
  const ImVec2 all = ImGui::GetIO().DisplaySize;
  const float most = std::min(dp(280), all.x - 2 * dp(16)), h = wrapped_height(c.tip, kTip, most) + 2 * dp(7);
  const float w = std::min(std::ceil(text_width(c.tip, kTip)) + 1, most) + 2 * dp(11), gap = dp(6);
  // under the control, or over it where the window ends; and inside the window
  float x = std::round(static_cast<float>(c.tip_at.x0 + c.tip_at.x1) / 2 - w / 2),
        y = static_cast<float>(c.tip_at.y1) + gap;
  if (y + h > all.y - dp(4)) y = static_cast<float>(c.tip_at.y0) - gap - h;
  x = std::clamp(x, dp(6), std::max(all.x - w - dp(6), dp(6)));
  const Box box{x, std::max(y, 0.f), w, h};
  fill(box, 9, skin::rgba(58, 62, 69), on);
  outline(box, 9, skin::white(36), 1, on);
  wrapped(box.x + dp(11), box.y + dp(7), most, c.tip, kTip, skin::kText, 2, on);
}

namespace ui {

void set_dialog_words(std::string cancel, std::string save) {
  core().dialog->cancel = std::move(cancel);
  core().dialog->save = std::move(save);
}
void set_dialog_place(const Box &at) {
  core().dialog->place = at;
  core().dialog->notices_over = INFINITY;
}
void keep_notices_over(float y) { core().dialog->notices_over = y; }

void ask_choice(std::string title, std::vector<std::string> labels, int chosen, std::function<void(int)> picked) {
  DialogState &d = *core().dialog;
  d.open(DialogState::Kind::Choice, std::move(title));
  d.labels = std::move(labels);
  d.chosen = chosen;
  d.picked = std::move(picked);
}

void ask_number(NumberQuestion q) {
  DialogState &d = *core().dialog;
  d.open(DialogState::Kind::Number, q.title);
  std::snprintf(d.typed, sizeof d.typed, "%s", q.value.c_str());
  d.number = std::move(q);
}

void ask_confirm(std::string title, std::string message, std::string yes, std::function<void()> on_yes, bool danger,
                 std::function<void()> on_no) {
  DialogState &d = *core().dialog;
  d.open(DialogState::Kind::Confirm, std::move(title));
  d.message = std::move(message);
  d.yes = std::move(yes);
  d.on_yes = std::move(on_yes), d.on_no = std::move(on_no);
  d.danger = danger;
}

void notice(std::string words, double seconds) {
  DialogState &d = *core().dialog;
  if (d.notices.size() >= 5) d.notices.erase(d.notices.begin());
  d.notices.push_back({std::move(words), seconds, 0});
  core().fresh_input = true;
}

}  // namespace ui
}  // namespace kp::desk
