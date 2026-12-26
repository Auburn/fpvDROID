// Windows: which driver the adapters have, and fpvdroid_driver.exe started to change it.
#include "platform/adapters_win.h"

#include <objbase.h>
#include <shellapi.h>

#include <algorithm>
#include <cstdio>

#include "app/text.h"
#include "driver/install.h"
#include "platform/bus.h"

namespace kp::desk {

using driver::Device;

// This one of them, by its place on the bus; null: gone since, or Windows does not say where it is.
const Device *device_of(const std::vector<Device> &devices, const Adapter &a) {
  const Device *it = nullptr;
  for (const Device &d : devices) {
    if (d.vid != a.vid || d.pid != a.pid || d.port != a.port) continue;
    if (!it || d.bus == a.bus) it = &d;  // (the port alone names it, but for two on the same port of two controllers)
  }
  return it;
}

// By Plug and Play's records alone. Whether another program has the adapter open is not told by them: opening it finds
// out, and holder_win.cpp which one.
void find_access(std::vector<Adapter> &adapters) {
  const std::vector<Device> devices = driver::adapters(false);
  for (Adapter &a : adapters) {
    const Device *it = device_of(devices, a);
    if (!it) continue;  // gone since, or Windows does not say where it is: opening it will tell
    a.driver = it->service;
    if (!it->winusb()) a.access = Adapter::Access::WrongDriver;
  }
}

std::wstring own_folder() {
  std::wstring path(1024, 0);
  path.resize(GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size())));
  return path.substr(0, path.find_last_of(L'\\') + 1);
}

HelperRun run_helper(const std::wstring &command, const StartHelper &start) {
  HelperRun r;
  // What it has to say comes through a pipe: a program with more rights gives its starter no output and no input
  GUID id;
  wchar_t name[80] = L"";
  if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, name, ARRAYSIZE(name))) return r;
  const std::wstring pipe = std::wstring(L"fpvdroid-setup-") + name;
  const HANDLE in =
      CreateNamedPipeW((L"\\\\.\\pipe\\" + pipe).c_str(), PIPE_ACCESS_INBOUND | FILE_FLAG_FIRST_PIPE_INSTANCE,
                       PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 0, 64 << 10, 0, nullptr);
  if (in == INVALID_HANDLE_VALUE) {
    r.error = GetLastError();
    return r;
  }
  if (const HANDLE process = start(own_folder() + L"fpvdroid_driver.exe", command + L" --pipe " + pipe, &r.error)) {
    r.started = true;
    r.ended = WaitForSingleObject(process, 180000) == WAIT_OBJECT_0;
    if (r.ended) GetExitCodeProcess(process, &r.code);
    CloseHandle(process);
    char part[4096];
    DWORD n = 0, waiting = 0;  // (what it wrote stays in the pipe after it has gone; nothing, if it never wrote)
    while (r.ended && PeekNamedPipe(in, nullptr, 0, nullptr, &waiting, nullptr) && waiting &&
           ReadFile(in, part, sizeof part, &n, nullptr) && n)
      r.words.append(part, n);
  }
  CloseHandle(in);
  return r;
}

namespace {

// With an administrator's rights, which Windows asks the user for first, whatever is on the screen
HANDLE start_elevated(const std::wstring &program, const std::wstring &arguments, DWORD *error) {
  const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
  SHELLEXECUTEINFOW x{};
  x.cbSize = sizeof x;
  x.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
  // Asked for a window of this app's, the question comes to the front; for none, it may wait in the task bar
  DWORD owner = 0;
  const HWND front = GetForegroundWindow();
  if (front) GetWindowThreadProcessId(front, &owner);
  x.hwnd = owner == GetCurrentProcessId() ? front : nullptr;
  x.lpVerb = L"runas";
  x.lpFile = program.c_str();
  x.lpParameters = arguments.c_str();
  x.nShow = SW_HIDE;
  const BOOL ok = ShellExecuteExW(&x);
  *error = ok ? 0 : GetLastError();
  if (SUCCEEDED(com)) CoUninitialize();
  return ok ? x.hProcess : nullptr;
}

HelperRun run_elevated(const wchar_t *command) {
  const HelperRun r = run_helper(command, start_elevated);
  // (into the log: what the adapters have now, which the user is only told of where something is left to do)
  if (r.ended)
    std::fprintf(stderr, "platform: fpvdroid_driver %ls ended with %lu:\n%s\n", command, r.code, r.words.c_str());
  return r;
}

}  // namespace

std::string outcome(const HelperRun &r) {
  if (!r.started) {
    if (r.error == ERROR_CANCELLED) return tr(Txt::setup_refused);
    if (r.error == ERROR_FILE_NOT_FOUND || r.error == ERROR_PATH_NOT_FOUND) return tr(Txt::setup_files_missing);
    return driver::system_error(r.error);
  }
  if (!r.ended) return tr(Txt::setup_too_long);
  if (r.code == driver::kDone) return {};
  if (r.code == driver::kRestartNeeded) return tr(Txt::setup_restart);
  return r.words.empty() ? "fpvdroid_driver: " + driver::system_error(r.code) : r.words;
}

GivenBack given_back(const HelperRun &r) {
  GivenBack g;
  g.restart = r.ended && r.code == driver::kRestartNeeded;
  g.others = r.ended && r.code == driver::kOthersLeft;
  if (!g.restart && !g.others) g.failed = outcome(r);
  return g;
}

// All adapters of these kinds at once: Windows binds a driver to the USB id, not to one stick.
std::string set_up_adapter(const Adapter *) { return outcome(run_elevated(L"install")); }
GivenBack give_adapter_back(const Adapter *) { return given_back(run_elevated(L"remove")); }
bool set_up_there() { return !driver::packages(driver::kInfName).empty(); }

}  // namespace kp::desk
