// Linux: /proc/stat, and /proc/<pid>/stat of every process, which anybody may read.
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <sstream>

#include "platform/processor.h"
#include "platform/program_name.h"

namespace kp::desk {

unsigned long this_process() { return static_cast<unsigned long>(getpid()); }

ProcessorLook look_at_processor() {
  namespace fs = std::filesystem;
  ProcessorLook look;
  const double tick = 1. / static_cast<double>(sysconf(_SC_CLK_TCK));
  {
    // "cpu  user nice system idle iowait irq softirq steal ...": the times of guests after those are in user already
    std::ifstream f("/proc/stat");
    std::string cpu;
    f >> cpu;
    for (int i = 0; i < 8; i++) {
      double ticks = 0;
      f >> ticks;
      look.all += ticks * tick;
      if (i == 3 || i == 4) look.idle += ticks * tick;
    }
  }
  std::error_code ec;
  for (fs::directory_iterator e("/proc", ec), end; !ec && e != end; e.increment(ec)) {
    const std::string pid = e->path().filename();
    if (pid.find_first_not_of("0123456789") != pid.npos) continue;
    std::ifstream f(e->path() / "stat");
    std::string s;
    std::getline(f, s, '\0');
    // "123 (name) S parent ...": a name may have spaces and brackets in it
    const size_t open = s.find('('), close = s.rfind(')');
    if (open == s.npos || close == s.npos) continue;  // (it has just ended)
    std::istringstream rest(s.substr(close + 1));
    std::string state, skipped;
    unsigned long parent = 0, user = 0, system = 0;
    uint64_t begun = 0;
    rest >> state >> parent;
    for (int field = 5; field < 14; field++) rest >> skipped;
    rest >> user >> system;
    for (int field = 16; field < 22; field++) rest >> skipped;
    rest >> begun;
    constexpr unsigned long kKernel = 2;  // the parent of the kernel's own threads
    if (!rest || parent == kKernel) continue;
    const unsigned long n = std::stoul(pid);
    std::string file = program_name(n);  // (of another user's program only the name that it goes by is to be had)
    if (file.empty()) file = s.substr(open + 1, close - open - 1);
    look.programs.push_back({n, parent, begun, std::move(file), static_cast<double>(user + system) * tick});
  }
  return look;
}

}  // namespace kp::desk
