// fpvDROID desktop, Windows: how the app starts fpvdroid_driver.exe and hears what came of it. A header of its own for
// the tests, which start it without an administrator's rights.
#pragma once
#include <functional>
#include <string>

#include <windows.h>

#include "app/ports.h"
#include "driver/devices.h"

namespace kp::desk {

struct HelperRun {
  bool started = false, ended = false;
  DWORD error = 0;    // not started: why
  DWORD code = 0;     // ended: its exit code (driver::Exit)
  std::string words;  // ... and what it said
};
// Starts the program with these arguments; null, and *error, where that failed.
using StartHelper = std::function<HANDLE(const std::wstring &program, const std::wstring &arguments, DWORD *error)>;
const driver::Device *device_of(const std::vector<driver::Device> &devices, const Adapter &a);
HelperRun run_helper(const std::wstring &command, const StartHelper &start);  // waits for its end
std::string outcome(const HelperRun &r);  // "", or why it is not done, for the status line
GivenBack given_back(const HelperRun &r);  // ... of a removal
std::wstring own_folder();                // this program's, with the slash at its end

// The program of this user's session, but for this one, that has a device open to read and write: 0, none was found.
// object: the device by its name in the kernel ("\Device\USBPDO-7").
DWORD who_has_open(const std::wstring &object);
// What ask() answers, on a thread of its own: "" when it takes longer than 0.5 s. It is left to itself then, and until it
// is over nothing else is asked, and the answer is "" at once.
std::string answer_in_time(std::function<std::string()> ask);

}  // namespace kp::desk
