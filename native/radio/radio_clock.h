// fpvDROID radio: the clock the radio's rules and threads go by.
#pragma once
#include <chrono>
#include <cstdint>

namespace kp {

// ms of the steady clock
inline int64_t now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}
// Seconds since t.
inline double since_s(std::chrono::steady_clock::time_point t) {
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count();
}

}  // namespace kp
