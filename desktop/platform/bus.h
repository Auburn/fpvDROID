// fpvDROID desktop: what platform/bus.cpp, which lists the adapters with libusb on every system, asks of each.
#pragma once
#include <vector>

#include "platform/platform.h"

namespace kp::desk {

// Fills in access and driver of the adapters just listed, without opening one. (bus.cpp has macOS's: none is refused.)
void find_access(std::vector<Adapter> &adapters);

}  // namespace kp::desk
