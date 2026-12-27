#include "system_ports.h"

#include <chrono>

#include "platform/platform.h"

namespace kp::desk {

SystemPorts system_ports() {
  SystemPorts s;
  s.now_ms = [] {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
  };
  s.list_adapters = list_adapters;
  s.set_up_adapter = set_up_adapter;
  s.give_adapter_back = give_adapter_back;
  s.set_up_there = set_up_there;
  s.who_has = who_has;
  s.processor_use = processor_use;
  s.keep_screen_on = keep_screen_on;
  s.videos_folder = videos_folder;
  s.downloads_folder = downloads_folder;
  s.log_file = log_file;
  s.system_line = system_line;
  s.free_bytes = free_bytes;
  s.open_folder = open_folder;
  s.open_url = open_url;
  s.https_get = https_get;
  return s;
}

SystemPorts simulated_ports() {
  SystemPorts s = system_ports();
  // (on USB 3 already: the engine then asks no real bus to switch it)
  s.list_adapters = [] {
    return std::vector<Adapter>{
        {.bus = 1, .port = "1", .vid = 0x0bda, .pid = 0xb812, .speed = 4, .access = Adapter::Access::Ok, .driver = ""}};
  };
  s.set_up_adapter = [](const Adapter *) { return std::string(); };
  s.give_adapter_back = [](const Adapter *) { return GivenBack{}; };
  s.set_up_there = [] { return true; };
  s.who_has = [](const Adapter &) { return std::string(); };
  s.https_get = [](const std::string &, int) { return std::string(); };
  return s;
}

}  // namespace kp::desk
