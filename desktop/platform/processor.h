// fpvDROID desktop: what each program has had of the processor so far, as the system counts it, and what came to it from one
// such look to a later one. Under processor_use (platform.h), and apart from it for the tests, which make looks of their own.
//
// The system counts by the process, and forgets one that has ended. A compiler is a process for each file, there for a second
// or two: so there are more looks than answers, and what the ended ones had by the last look at them is kept (add()).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "app/ports.h"

namespace kp::desk {

struct ProcessorLook {
  struct Program {
    unsigned long pid = 0, parent = 0;
    uint64_t begun = 0;  // when, by any clock: pids are given out again
    std::string file;    // its file's name: "ffmpeg"
    double used = 0;     // s, of one core
    bool ended = false;  // ... as last seen
  };
  double all = 0, idle = 0;  // s, of all the cores together: that there have been, and that nobody had a use for
  std::vector<Program> programs;  // without the system's own work
};
ProcessorLook look_at_processor();  // none in it: the system does not tell
unsigned long this_process();       // its pid

// `now` comes to what was `seen` before it: what has ended since stays in that.
void add(ProcessorLook &seen, ProcessorLook now);

// What was done between the looks, and by which programs the most, all of a program's processes together. Not by this one,
// `self`, nor by what it has started itself (on Linux it makes clips with ffmpeg). The programs are named by their files.
struct ProcessorShares {
  ProcessorUse use;
  std::vector<unsigned long> pids;  // of each of use.programs its busiest process; 0: all have ended
};
ProcessorShares between(const ProcessorLook &before, const ProcessorLook &now, unsigned long self);

}  // namespace kp::desk
