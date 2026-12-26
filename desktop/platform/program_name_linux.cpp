#include "platform/program_name.h"

#include <filesystem>

namespace kp::desk {

namespace fs = std::filesystem;

std::string program_name(unsigned long pid) {
  std::error_code gone;
  const std::string file = fs::read_symlink(fs::path("/proc") / std::to_string(pid) / "exe", gone).filename();
  // (" (deleted)": the program was updated while it ran, as browsers often are)
  const std::string name = file.substr(0, file.find(" (deleted)"));
  return can_be_read(name) ? name : "";
}

}  // namespace kp::desk
