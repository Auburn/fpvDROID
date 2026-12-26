// Linux, macOS: a file with a lock on it says that there is one, and which process it is; a signal asks it.
#include "one_app.h"

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <chrono>
#include <csignal>
#include <cstdlib>
#include <thread>

#include "platform/platform.h"

namespace kp::desk {

namespace {
volatile std::sig_atomic_t g_asked = 0;
}

struct OneApp::Impl {
  int file = -1;
};

OneApp::OneApp(const std::string &name, bool ask) : _i(std::make_unique<Impl>()) {
  _i->file = ::open((config_folder() + "/" + name + ".lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
  if (_i->file < 0) {  // (no folder to be had: nothing to be told by, and no reason not to run)
    _first = true;
    return;
  }
  for (int waited = 0; waited < kWaitMs; waited += 100) {
    if (flock(_i->file, LOCK_EX | LOCK_NB) == 0) {
      std::signal(SIGUSR1, [](int) { g_asked = 1; });  // (before the number is there to be read)
      const std::string me = std::to_string(getpid());
      _first = true;
      if (ftruncate(_i->file, 0) != 0 || pwrite(_i->file, me.data(), me.size(), 0) < 0) return;  // (cannot be asked)
      return;
    }
    char pid[16] = "";
    if (pread(_i->file, pid, sizeof pid - 1, 0) > 0)
      if (const int other = std::atoi(pid); other > 1 && kill(other, ask ? SIGUSR1 : 0) == 0) return;
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
}

OneApp::~OneApp() {
  going();
  if (_i->file >= 0) ::close(_i->file);  // (the lock goes with it. The file stays: another may be waiting for it)
}

bool OneApp::asked_to_show() {
  if (!g_asked) return false;
  g_asked = 0;
  return true;
}

void OneApp::going() {
  if (_first && _i->file >= 0 && ftruncate(_i->file, 0) != 0) return;  // (then it is asked in vain)
}

}  // namespace kp::desk
