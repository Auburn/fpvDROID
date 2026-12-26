#include "platform/program_name.h"

#include <windows.h>

#include <vector>

#include "driver/devices.h"

namespace kp::desk {

std::string program_name(DWORD pid) {
  const HANDLE program = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!program) return {};
  std::wstring path(4096, 0);
  DWORD chars = static_cast<DWORD>(path.size());
  const BOOL told = QueryFullProcessImageNameW(program, 0, path.data(), &chars);
  CloseHandle(program);
  if (!told) return {};
  path.resize(chars);
  // Its FileDescription, which the Task Manager shows too: "Google Chrome"
  std::vector<BYTE> info(GetFileVersionInfoSizeW(path.c_str(), nullptr));
  struct Language {
    WORD language, page;
  } *language = nullptr;
  UINT size = 0;
  if (!info.empty() && GetFileVersionInfoW(path.c_str(), 0, static_cast<DWORD>(info.size()), info.data()) &&
      VerQueryValueW(info.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<void **>(&language), &size) &&
      size >= sizeof *language) {
    wchar_t key[80], *text = nullptr;
    swprintf_s(key, L"\\StringFileInfo\\%04x%04x\\FileDescription", language->language, language->page);
    if (VerQueryValueW(info.data(), key, reinterpret_cast<void **>(&text), &size) && size > 1) {
      const std::wstring description = text;
      const std::string name = driver::utf8(description);
      constexpr size_t kLongestName = 40;  // (some have a sentence there)
      if (description.size() <= kLongestName && can_be_read(name)) return name;
    }
  }
  const std::wstring file = path.substr(path.find_last_of(L'\\') + 1);
  const std::string name = driver::utf8(file.substr(0, file.find_last_of(L'.')));
  return can_be_read(name) ? name : "";
}

}  // namespace kp::desk
