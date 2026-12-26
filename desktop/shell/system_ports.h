// fpvDROID desktop: SystemPorts (app/ports.h) as the running app has them: platform/platform.h's.
#pragma once
#include "app/ports.h"

namespace kp::desk {
SystemPorts system_ports();
// In place of the bus, for fpvdroid_sim: one adapter, always there and usable.
SystemPorts simulated_ports();
}  // namespace kp::desk
