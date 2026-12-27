// fpvDROID desktop, Linux: a call over the system's D-Bus, which is how one of its services is asked for something.
// libdbus is taken where the system has it as the program runs, so that the app needs no version of it.
#pragma once
#include <cstdint>
#include <memory>
#include <variant>
#include <vector>

namespace kp::desk {

class DBus {
public:
  static std::unique_ptr<DBus> open();  // null: no libdbus, or no such bus
  virtual ~DBus() = default;
  using Value = std::variant<int32_t, uint64_t>;
  // False: refused, or nobody there.
  virtual bool call(const char *to, const char *path, const char *interface, const char *method,
                    const std::vector<Value> &args) = 0;
};

}  // namespace kp::desk
