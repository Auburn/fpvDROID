// SPDX-License-Identifier: GPL-2.0-or-later
//
// Pairing window state machine: stays open for 120 s, a second press cancels it,
// and its result (Ok / Failed) is held for 6 s so the UI can display confirmation.
// Aligned with OpenOFDM/tinkerglass-mod-fpvos (include/fpvos_bind.h) and kestrel-gnd.
#pragma once
#include <cstdint>

namespace fpvos {

inline constexpr int64_t kBindWindowMs = 120000;
inline constexpr int64_t kBindResultMs = 6000;

enum class BindState { Idle = 0, Running, Ok, Failed };

struct BindControl {
  BindState state = BindState::Idle;
  int64_t since_ms = 0;

  void open(int64_t now_ms) {
    state = BindState::Running;
    since_ms = now_ms;
  }

  void cancel() { state = BindState::Idle; }

  void done(int64_t now_ms) {
    if (state == BindState::Running) {
      state = BindState::Ok;
      since_ms = now_ms;
    }
  }

  // Returns true once when the window expires with nothing bound.
  bool step(int64_t now_ms) {
    const int64_t elapsed = now_ms > since_ms ? now_ms - since_ms : 0;
    if (state == BindState::Running && elapsed >= kBindWindowMs) {
      state = BindState::Failed;
      since_ms = now_ms;
      return true;
    }
    if ((state == BindState::Ok || state == BindState::Failed) && elapsed >= kBindResultMs) {
      state = BindState::Idle;
    }
    return false;
  }

  // Seconds remaining in the pairing window, rounded up; 0 when closed.
  int left_s(int64_t now_ms) const {
    if (state != BindState::Running) return 0;
    const int64_t elapsed = now_ms > since_ms ? now_ms - since_ms : 0;
    if (elapsed >= kBindWindowMs) return 0;
    return int((kBindWindowMs - elapsed + 999) / 1000);
  }

  const char *name() const {
    switch (state) {
      case BindState::Running: return "running";
      case BindState::Ok: return "ok";
      case BindState::Failed: return "failed";
      default: return "idle";
    }
  }
};

}  // namespace fpvos
