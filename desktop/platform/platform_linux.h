// fpvDROID desktop, Linux: the parts of the platform folder that its tests try one by one, with files of their own in
// place of the system's.
#pragma once
#include <string>
#include <vector>

#include "platform/platform.h"

namespace kp::desk {

// Another program run to its end, with no shell in between: argv as it is. Its input is empty.
struct ChildRun {
  bool started = false, ended = false;  // not ended: it took too long and was stopped
  int code = -1;                        // its exit status (128 + n: ended by signal n)
  std::string out, err;
};
ChildRun run_child(const std::vector<std::string> &argv, int timeout_ms);

// A folder of the user's as ~/.config/user-dirs.dirs (`text`) names it: XDG_VIDEOS_DIR="$HOME/Videos". "": it does not.
std::string user_dir(const std::string &text, const std::string &name, const std::string &home);

// find_access (bus.h), with these in place of /sys and /dev.
void find_access(std::vector<Adapter> &adapters, const std::string &sys, const std::string &dev);
std::string who_has(const Adapter &a, const std::string &sys, const std::string &dev);  // ... and who_has

// How the set-up script is to be started by root: the file itself where nobody but root can have changed it, else its
// text, for the shell. Empty: there is no such file.
std::vector<std::string> setup_command(const std::string &script, const std::string &verb);
// The script's exit code where a kernel driver could not be got rid of: that takes a restart. (Windows' has the same:
// driver::kRestartNeeded)
inline constexpr int kRestartNeeded = 5;
std::string setup_outcome(const ChildRun &r);  // "", or why it is not done, for the status line

// A nicer place in the queue for the calling thread, which only the system's RealtimeKit gives an ordinary user.
bool ask_realtime_kit(int nice);

}  // namespace kp::desk
