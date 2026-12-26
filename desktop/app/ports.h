// fpvDROID desktop: what the rules ask of the system, handed in, so that a test can put its own in place: a clock it moves by
// hand, adapters it plugs in and out, a folder of its own. In the app they are platform/platform.h's (shell/system_ports.cpp).
#pragma once
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "engine.h"

namespace kp::desk {

// What came of giving the adapter back to Wi-Fi.
struct GivenBack {
  std::string failed;    // why it was not done; "": it was
  bool restart = false;  // ... but for what the system does only as it starts
  bool others = false;   // ... and another program's driver (Zadig's) is still there, which an adapter may get elsewhere
};

// How busy the computer's processor was, all of its cores together, and which programs had the most of it.
struct ProcessorUse {
  static constexpr size_t kMost = 4;  // (so any that had a quarter of it is among them)
  struct Program {
    std::string name;  // "ffmpeg", by the name its maker or else its file gives it; "": not known
    double share = 0;  // of the whole processor, 0..1
  };
  double whole = 0;               // 0..1
  std::vector<Program> programs;  // others than this app, the busiest first
};

struct SystemPorts {
  std::function<int64_t()> now_ms;  // a steady clock, ms: the one every time in the rules is of
  // the adapters (platform.h says of each what it does and how long it may take)
  std::function<std::vector<Adapter>()> list_adapters;
  std::function<std::string(const Adapter *)> set_up_adapter;     // these two block, for as long as the user takes
  std::function<GivenBack(const Adapter *)> give_adapter_back;
  std::function<bool()> set_up_there;
  std::function<std::string(const Adapter &)> who_has;  // the program that has it open: "Google Chrome"; "": not known
  // the system
  // One look, which finds what the programs have used since the one before: a program that ends between two has had some more.
  // With `answer` what the looks since the last answer add up to (the first says nothing); else nothing.
  std::function<ProcessorUse(bool answer)> processor_use;
  std::function<void(bool)> keep_screen_on;
  std::function<std::string()> videos_folder, downloads_folder, log_file, system_line;
  std::function<std::optional<int64_t>(const std::string &path)> free_bytes;
  std::function<bool(const std::string &)> open_folder, open_url;
  std::function<std::string(const std::string &url, int timeout_ms)> https_get;  // blocks
};

// Work that blocks, off the session's thread: one job at a time, in the order asked for. done() comes on the session's
// thread, in one of its turns after the job is over; it does not come once the session has ended. A test's runs a job when
// it is told to.
class Worker {
public:
  virtual ~Worker() = default;
  virtual void run(const char *what, std::function<void()> job, std::function<void()> done) = 0;
};

}  // namespace kp::desk
