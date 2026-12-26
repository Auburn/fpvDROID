// fpvDROID desktop: what a Display does that does not say otherwise. See display.h.
#include "display.h"

#include "latency.h"

namespace kp::desk {

int64_t Display::shown_at(uint64_t) { return LatencyMeter::kUnknown; }

bool Display::read_back(std::vector<uint8_t> &, int &, int &) { return false; }

}  // namespace kp::desk
