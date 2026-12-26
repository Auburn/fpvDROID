// Windows: a mutex says that there is one, and an event, there for as long as that one is to be asked, asks it.
#include "one_app.h"

#include <windows.h>

namespace kp::desk {

struct OneApp::Impl {
  HANDLE running = nullptr, show = nullptr;
};

OneApp::OneApp(const std::string &name, bool ask) : _i(std::make_unique<Impl>()) {
  const std::wstring base = L"Local\\" + std::wstring(name.begin(), name.end());  // (of this user's session)
  const std::wstring show = base + L".show";
  _i->running = CreateMutexW(nullptr, FALSE, (base + L".running").c_str());
  for (int waited = 0; waited < kWaitMs; waited += 100) {
    // (left behind by one that has ended, it is this one's too: Windows lets go of it with the process)
    const DWORD got = _i->running ? WaitForSingleObject(_i->running, 100) : WAIT_OBJECT_0;
    if (got == WAIT_OBJECT_0 || got == WAIT_ABANDONED) {
      _i->show = CreateEventW(nullptr, TRUE, FALSE, show.c_str());
      _first = true;
      return;
    }
    if (const HANDLE shows = OpenEventW(EVENT_MODIFY_STATE, FALSE, show.c_str())) {
      // The user has just started this one: it may come to the front, and may let the other
      if (ask) AllowSetForegroundWindow(ASFW_ANY), SetEvent(shows);
      CloseHandle(shows);
      return;
    }
  }
}

OneApp::~OneApp() {
  going();
  if (_first && _i->running) ReleaseMutex(_i->running);
  if (_i->running) CloseHandle(_i->running);
}

bool OneApp::asked_to_show() {
  if (!_i->show || WaitForSingleObject(_i->show, 0) != WAIT_OBJECT_0) return false;
  ResetEvent(_i->show);
  return true;
}

void OneApp::going() {
  if (_i->show) CloseHandle(_i->show);
  _i->show = nullptr;
}

}  // namespace kp::desk
