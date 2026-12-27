// Windows: every process with its times, by the one call that the Task Manager goes by too: it asks no right to any of them,
// nor opens one.
#include <windows.h>

#include <winternl.h>

#include <chrono>
#include <cstring>

#include "driver/devices.h"
#include "platform/processor.h"

namespace kp::desk {

namespace {
// "ffmpeg.exe" -> "ffmpeg"
std::string name_of(const UNICODE_STRING &file) {
  std::wstring name(file.Buffer, file.Length / sizeof(wchar_t));
  if (name.size() > 4 && _wcsicmp(name.c_str() + name.size() - 4, L".exe") == 0) name.resize(name.size() - 4);
  return driver::utf8(name);
}
}  // namespace

unsigned long this_process() { return GetCurrentProcessId(); }

ProcessorLook look_at_processor() {
  ProcessorLook look;
  using Ask = NTSTATUS(NTAPI *)(SYSTEM_INFORMATION_CLASS, void *, ULONG, ULONG *);
  static const auto ask = reinterpret_cast<Ask>(
      reinterpret_cast<void *>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation")));
  constexpr NTSTATUS kTooSmall = static_cast<NTSTATUS>(0xC0000004);
  std::vector<uint64_t> room(1 << 17);  // 1 MB: some 450 processes with their threads take 0.6
  NTSTATUS rc = kTooSmall;
  for (int tries = 0; ask && rc == kTooSmall && tries < 5; tries++) {
    ULONG need = 0;
    rc = ask(SystemProcessInformation, room.data(), static_cast<ULONG>(room.size() * sizeof room[0]), &need);
    if (rc == kTooSmall) room.resize((need + (256 << 10)) / sizeof room[0]);
  }
  if (rc < 0 || !ask) return look;
  look.all = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count() *
             GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);

  const auto *at = reinterpret_cast<const BYTE *>(room.data());
  for (;;) {
    SYSTEM_PROCESS_INFORMATION p;
    std::memcpy(&p, at, sizeof p);
    // (Windows' header has these as Reserved1: how much memory, cycles, then when it was made, and its times)
    struct {
      LONGLONG others[3], made, user, kernel;
    } t;
    static_assert(sizeof t == sizeof p.Reserved1);
    std::memcpy(&t, p.Reserved1, sizeof t);
    const double used = static_cast<double>(t.user + t.kernel) * 1e-7;
    const auto pid = static_cast<unsigned long>(reinterpret_cast<ULONG_PTR>(p.UniqueProcessId));
    constexpr unsigned long kIdle = 0, kWindows = 4;  // (the latter is Windows' own work, in no program)
    if (pid == kIdle)
      look.idle = used;
    else if (pid != kWindows && p.ImageName.Buffer)
      look.programs.push_back({pid, static_cast<unsigned long>(reinterpret_cast<ULONG_PTR>(p.Reserved2)),
                               static_cast<uint64_t>(t.made), name_of(p.ImageName), used});
    if (!p.NextEntryOffset) break;
    at += p.NextEntryOffset;
  }
  return look;
}

}  // namespace kp::desk
