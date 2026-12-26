// fpvDROID desktop, Windows: the driver put in and taken out. All that runs with an administrator's rights is here, in
// fpvdroid_driver.exe (main.cpp), which does its one thing and ends; the app starts it (platform/adapters_win.cpp) and
// never has those rights itself.
#pragma once
#include <functional>
#include <set>
#include <string>

#include "driver/devices.h"
#include "driver/package.h"

namespace kp::desk::driver {

enum class Command { Help, Status, Install, Remove };
struct Request {
  Command command = Command::Help;
  std::wstring pipe;  // where the app reads what came of it, "": nowhere
};
Request parse(int argc, const wchar_t *const *argv);  // Help for anything it does not know

// The program's exit codes, which the installer goes by too (windows/fpvdroid.iss). Status: Done where every adapter that
// is plugged in has WinUSB. RestartNeeded: done, but for what Windows only does as it starts (linux/fpvdroid-setup-adapter
// ends with the same number for that). OthersLeft: given back, with another program's WinUSB package still on the PC.
enum Exit { kDone = 0, kFailed = 1, kUsage = 2, kRefused = 3, kNotSetUp = 4, kRestartNeeded = 5, kOthersLeft = 6 };

struct Outcome {
  Exit code = kDone;
  std::string words;  // Failed and Refused: why, in half a sentence; else what the adapters have now, a line each
};
using Say = std::function<void(const std::string &)>;  // a line about what is being done

Outcome status(const Say &say);
Outcome install(const std::string &inf_text, const Say &say);  // an administrator's rights
Outcome remove(const Say &say);                                // an administrator's rights

// Why the adapters cannot be taken just now, "" where they can: one of them is this PC's network connection.
std::string refusal(const std::vector<Device> &present);
std::string line_of(const Device &d);  // "0bda:b812 on port 1.4: WINUSB (oem12.inf, fpvDROID)"

// What came of an installation (winusb) or a removal, by what the adapters that are plugged in have after it. restart:
// Windows wants one, and what they have until then is no failure.
Outcome ended(const std::vector<Device> &present, bool winusb, bool restart);
// ... and of a removal on a PC that has other programs' packages of the same kind ("oem5.inf, libwdi").
Outcome with_others(Outcome o, const std::set<std::string> &others);

}  // namespace kp::desk::driver
