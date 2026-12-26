// fpvDROID desktop, Windows: the adapter given back to Wi-Fi without the app's window: fpvdroid.exe --give-back, which the
// Start menu's "Give the adapter back to Wi-Fi" runs (windows/fpvdroid.iss). For whoever is done with fpvDROID and wants
// the adapter for Wi-Fi again: one question, Windows' own after it, and what came of it, all in one box.
#pragma once
#include <functional>
#include <string>

#include "app/ports.h"
#include "shell/one_app.h"

namespace kp::desk {

// Back when the box is closed. Not app.first(): fpvDROID is open and may have the adapter, so nothing is done, and that is
// said. box: this one, among others like it. Returns the program's exit code: 0, also for a No. (shown: for the test, each
// time the box says something else)
int give_back_alone(const SystemPorts &system, OneApp &app, OneApp &box,
                    const std::function<void(void *window, const std::string &words)> &shown = {});

}  // namespace kp::desk
