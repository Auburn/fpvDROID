// When to go after an air unit that has been told to move to another channel.
#pragma once
#include <cstdint>

namespace app::solo {

// The air unit goes some 0.6 s after the move command (measured on the goggles' own moves), and it must hear replies
// until then: an app that left with the last copy of the command, after 0.5 s, moved it 3 times of 21, and replies that
// went on moved it 6 times of 6. So the old channel is kept until the pictures there have stopped.
enum class MoveNext { Stay, Leave, Again };
constexpr int64_t kMoveLeast = 700;    // ms from the command's first copy: not gone before, whatever the picture does
constexpr int64_t kMoveQuiet = 200;    // ms without a picture: the air unit has gone
constexpr int64_t kMoveGiveUp = 1800;  // ms: pictures still come, the command was not taken: said again

inline MoveNext move_next_step(int64_t since_said_ms, int64_t since_picture_ms) {
  if (since_said_ms < kMoveLeast) return MoveNext::Stay;
  if (since_picture_ms >= kMoveQuiet) return MoveNext::Leave;
  return since_said_ms >= kMoveGiveUp ? MoveNext::Again : MoveNext::Stay;
}

}  // namespace app::solo
