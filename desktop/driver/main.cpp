// fpvdroid_driver: gives this PC's RTL8812BU adapters Microsoft's WinUSB driver, or gives them back to Wi-Fi
// (driver/install.h). The one part of fpvDROID that runs with an administrator's rights: its manifest has Windows ask
// for them at every start.
//   fpvdroid_driver install | remove | status
// status needs no such rights. To run it without being asked:  set __COMPAT_LAYER=RunAsInvoker
#include <shlobj.h>

#include <cstdio>

#include "driver/install.h"

using namespace kp::desk::driver;

namespace {

void print(const std::string &line) {
  const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
  DWORD mode = 0, n = 0;
  if (GetConsoleMode(out, &mode)) {
    const std::wstring w = wide(line + "\r\n");
    WriteConsoleW(out, w.data(), static_cast<DWORD>(w.size()), &n, nullptr);
  } else {
    std::printf("%s\n", line.c_str());
    std::fflush(stdout);
  }
}

std::string inf_text() {  // (in the program itself: the folder it is in may be one that anybody can write to)
  const HRSRC at = FindResourceW(nullptr, L"INF", RT_RCDATA);
  const HGLOBAL h = at ? LoadResource(nullptr, at) : nullptr;
  const void *data = h ? LockResource(h) : nullptr;
  return data ? std::string(static_cast<const char *>(data), SizeofResource(nullptr, at)) : std::string();
}

// To the app that started this. It has fewer rights than this program, so it is let do nothing in its name.
void tell(const std::wstring &pipe, const Outcome &o) {
  if (pipe.empty() || pipe.find_first_of(L"\\/") != std::wstring::npos) return;
  const HANDLE h = CreateFileW((L"\\\\.\\pipe\\" + pipe).c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                               SECURITY_SQOS_PRESENT | SECURITY_ANONYMOUS, nullptr);
  if (h == INVALID_HANDLE_VALUE) return;
  DWORD n = 0;
  WriteFile(h, o.words.data(), static_cast<DWORD>(o.words.size()), &n, nullptr);
  CloseHandle(h);
}

}  // namespace

int wmain(int argc, wchar_t **argv) {
  // Before anything else: from here on every DLL comes from Windows' own folder, never from this program's, where any
  // other program can have put one. (CMakeLists.txt: none but kernel32 is loaded yet)
  if (!SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32)) return kFailed;
  const Request r = parse(argc, argv);
  if (r.command == Command::Help) {
    print(
        "fpvdroid_driver install   gives this PC's RTL8812BU adapters the WinUSB driver, for fpvDROID\n"
        "fpvdroid_driver remove    gives them back to Windows' own Wi-Fi driver\n"
        "fpvdroid_driver status    says what driver they have");
    return kUsage;
  }
  Outcome o;
  if (r.command == Command::Status) {
    o = status(print);
  } else if (!IsUserAnAdmin()) {
    o = {kFailed, "an administrator's rights are needed"};
    print(o.words);
  } else {
    SetConsoleCtrlHandler(nullptr, TRUE);  // no Ctrl+C half way
    o = r.command == Command::Install ? install(inf_text(), print) : remove(print);
    print(o.words);
  }
  tell(r.pipe, o);
  return o.code;
}
