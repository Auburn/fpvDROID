// fpvDROID desktop: what each system does its own way, and is neither the window (SDL) nor the picture (display/).
#pragma once
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "app/engine.h"
#include "app/ports.h"
#include "app/state.h"

namespace kp::desk {

// ---- the process ----
// At its very start: the system's power saving kept off it (Windows' EcoQoS takes a chip bring-up from 9 to 51 s), its
// timers at 1 ms, its log and crash output to files. Undone when the process ends.
void process_starts();
#ifdef _WIN32
void windows_dlls_only();  // before that: no DLL is loaded from this program's folder, which may be Downloads
#endif
void present_thread_starts();  // on the render thread: its priority (Windows: MMCSS)
void keep_screen_on(bool on);  // (does nothing on Linux: there it is the window's, shell/app_window.cpp)

// ---- places (UTF-8, no slash at the end; made if they are not there) ----
std::string config_folder();   // the settings and the log
std::string log_file();        // the log of this run (process_starts opens it); the last run's: the same name with .1 after it
std::string videos_folder();   // the user's videos: clips go to fpvDROID in it (which the caller adds, here and below)
std::string downloads_folder();  // captures, logs and reports: fpvDROID in it
bool open_folder(const std::string &path);
bool open_url(const std::string &https_url);
std::optional<int64_t> free_bytes(const std::string &path);
std::string system_line();     // for the log: "Windows 11 26200, Ryzen 9 7950X, NVIDIA ..."

// ---- the processor: how busy it was, and which other programs took the most, over the looks since the last answer
// (SystemPorts::processor_use). macOS says nothing. Some 10 ms: not for the session's thread, nor the picture's. ----
ProcessorUse processor_use(bool answer);

// ---- the web, for the update check: a GET of an https address, "" when it fails. Blocks. ----
std::string https_get(const std::string &url, int timeout_ms);

// ---- the adapters on the bus (libusb), with whether each can be opened ----
std::vector<Adapter> list_adapters();
// Calls changed() from a thread of its own when an adapter may have come or gone. Null: this system does not tell; poll.
class BusWatch {
public:
  virtual ~BusWatch() = default;
};
std::unique_ptr<BusWatch> watch_bus(std::function<void()> changed);

// ---- the adapter made usable (SetupNeeded), and given back. Asks the user for an administrator's leave by the system's
// own prompt. Blocks until it is over: "" or why it failed. ----
std::string set_up_adapter(const Adapter *a);
GivenBack give_adapter_back(const Adapter *a);
// Whether what the set-up put in place is there (Windows: fpvDROID's driver package, Linux: the rule), with an adapter
// plugged in or without. Looks through some hundred files of the system's.
bool set_up_there();
// The program that has this adapter open, by the name its maker gives it ("Google Chrome"), or its file's ("PlayRX"). "": none
// was found, for want of the right to look into it, or because this system is not asked (macOS). Asked when the adapter has
// just been refused: 20 to 60 ms on Windows, 5 to 15 on Linux, and never more than 0.5 s.
std::string who_has(const Adapter &a);

}  // namespace kp::desk
