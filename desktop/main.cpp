// fpvDROID for the desktop. The app is in the folders beside this file: shell/app_window.h joins them.
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>  // (on Windows a window's program begins elsewhere: SDL calls main() from there, in UTF-8)

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <memory>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#endif

#include "app/text.h"
#include "app/versions.h"
#include "log.h"
#include "platform/platform.h"
#include "shell/app_window.h"
#include "shell/give_back.h"
#include "shell/system_ports.h"

using namespace kp::desk;

namespace {

#if defined(FPVDROID_SIM)
constexpr const char *kName = "fpvdroid_sim", *kSettings = "/settings_sim.json";
constexpr auto kPorts = simulated_ports;
#else
constexpr const char *kName = "fpvdroid", *kSettings = "/settings.json";
constexpr auto kPorts = system_ports;
#endif

// The radio's lines, with the time of each, into the log: stderr is that (platform.h process_starts)
void log_line(kp::LogLevel level, const char *line) {
  const auto now = std::chrono::system_clock::now();
  const std::time_t s = std::chrono::system_clock::to_time_t(now);
  const int ms = int(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000);
  std::tm t{};
#if defined(_WIN32)
  localtime_s(&t, &s);
#else
  localtime_r(&s, &t);
#endif
  std::fprintf(stderr, "%02d:%02d:%02d.%03d %c %s\n", t.tm_hour, t.tm_min, t.tm_sec, ms, "DIWE"[int(level)], line);
}

// Words for a terminal. On Windows a window's program has none of its own: the one it was started from is asked for.
void say(const std::string &words) {
#if defined(_WIN32)
  if (GetFileType(GetStdHandle(STD_OUTPUT_HANDLE)) == FILE_TYPE_UNKNOWN) {
    if (!AttachConsole(ATTACH_PARENT_PROCESS) || !std::freopen("CONOUT$", "w", stdout)) {
      SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, raw(Txt::app_name), words.c_str(), nullptr);
      return;
    }
    std::printf("\n");  // (the terminal has gone on to its next line already)
  }
#endif
  std::printf("%s\n", words.c_str());
  std::fflush(stdout);
}

}  // namespace

int main(int argc, char **argv) {
#if defined(_WIN32)
  windows_dlls_only();
#endif
  const Command command = read_command(std::vector<std::string>(argv + std::min(argc, 1), argv + argc));
  if (!command.wrong.empty()) return say(command.wrong), 2;
  if (command.help) return say(tr(Txt::command_help)), 0;
  if (command.version) return say(std::string(raw(Txt::app_name)) + " " + app_version() + " " + app_commit()), 0;

  kp::set_log_sink(log_line);
#if defined(_WIN32)
  if (command.give_back) {
    OneApp box(std::string(kName) + "_give_back");
    if (!box.first()) return 0;
    OneApp app(kName, false);  // (one that is open stays where it is: it would cover the box)
    if (app.first()) process_starts();
    return give_back_alone(kPorts(), app, box);
  }
#endif

  // (before the log is opened: that is the running one's)
  OneApp one(kName);
  if (!one.first()) return 0;
  process_starts();

  SystemPorts system = kPorts();
  auto settings = std::make_unique<SettingsStore>(config_folder() + kSettings);
  if (const auto ch = channel_named(command.channel)) settings->update([&](Settings &s) { choose_typed(s, *ch); });

  const std::string why = run_app(command, std::move(settings), std::move(system), one);
  if (why.empty()) return 0;
  std::fprintf(stderr, "app: no window: %s\n", why.c_str());
  SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, raw(Txt::app_name), tr(Txt::no_window, {why}).c_str(), nullptr);
  return 1;
}
