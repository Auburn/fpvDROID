// fpvDROID desktop: what the menu asks in a box of its own, and what it says in passing. Dialogs are inside the window (a
// window of the system's would take the picture through the compositor); one at a time, over the place set_dialog_place()
// gives. Called while a frame is built, or from anywhere on the window's thread; the answer comes by the callback, in a
// later frame. Escape, Cancel and a click beside it close one with no answer (ask_confirm(): with no).
#pragma once
#include <functional>
#include <string>
#include <vector>

#include "widgets.h"

namespace kp::desk::ui {

// The words every dialog has (the strings are the app's: "Cancel", "Save")
void set_dialog_words(std::string cancel, std::string save);
// Where dialogs and notices are put, and what is dimmed under a dialog: the menu. An empty box: the whole window.
void set_dialog_place(const Box &at);
// ... and in this frame, notices no lower than y: what is under it has buttons that they would hide. (A notice takes no
// click: one on it goes through to what it covers.)
void keep_notices_over(float y);

// One of a list; chosen: the one ticked (-1: none).
void ask_choice(std::string title, std::vector<std::string> labels, int chosen, std::function<void(int)> picked);

struct NumberQuestion {
  std::string title;
  std::string field;       // what the number is ("GB")
  std::string value;       // what stands there to begin with
  bool decimal = false;    // a point may be typed
  // Save was pressed: "" takes it; else what is wrong with it, said under the field, which stays open
  std::function<std::string(const std::string &)> save;
  std::string other;       // a third button's words ("": none)
  std::function<void()> on_other;
};
void ask_number(NumberQuestion q);

// yes: the button's words; danger: it takes something away for good (and does so only once the question has been there
// for a moment: core.h kNewS). on_no: it was said no to; neither is called where the question goes with the menu.
void ask_confirm(std::string title, std::string message, std::string yes, std::function<void()> on_yes, bool danger = false,
                 std::function<void()> on_no = {});

// A line that appears at the foot for a few seconds. Several wait their turn above each other.
void notice(std::string words, double seconds = 4);

}  // namespace kp::desk::ui
