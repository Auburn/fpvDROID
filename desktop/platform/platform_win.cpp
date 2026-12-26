// Windows' side of platform.h, but for the adapters (adapters_win.cpp).
#include "platform/platform.h"

#include <windows.h>

#include <avrt.h>
#include <dbghelp.h>
#include <fcntl.h>
#include <io.h>
#include <shellapi.h>
#include <shlobj.h>
#include <timeapi.h>
#include <winhttp.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <mutex>

#include "driver/devices.h"

namespace kp::desk {

using driver::utf8;
using driver::wide;

// ---- places ----

namespace {

std::wstring known_folder(const KNOWNFOLDERID &id) {
  PWSTR path = nullptr;
  std::wstring s;
  if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_CREATE, nullptr, &path))) s = path;
  CoTaskMemFree(path);
  while (s.size() > 3 && s.back() == L'\\') s.pop_back();
  return s;
}

std::wstring config_path() {
  static const std::wstring path = [] {
    const wchar_t *other = _wgetenv(L"FPVDROID_CONFIG");  // (the tests' own, for one that writes a log)
    const std::wstring s = other && *other ? other : known_folder(FOLDERID_RoamingAppData) + L"\\fpvDROID";
    CreateDirectoryW(s.c_str(), nullptr);
    return s;
  }();
  return path;
}

}  // namespace

std::string config_folder() { return utf8(config_path()); }
std::string log_file() { return utf8(config_path() + L"\\fpvdroid.log"); }
std::string videos_folder() { return utf8(known_folder(FOLDERID_Videos)); }
std::string downloads_folder() { return utf8(known_folder(FOLDERID_Downloads)); }

std::optional<int64_t> free_bytes(const std::string &path) {
  std::error_code ec;
  std::filesystem::path p(wide(path));
  while (!std::filesystem::exists(p, ec) && p.has_parent_path() && p != p.parent_path()) p = p.parent_path();
  ULARGE_INTEGER n;
  if (p.empty() || !GetDiskFreeSpaceExW(p.c_str(), &n, nullptr, nullptr)) return std::nullopt;
  return static_cast<int64_t>(n.QuadPart);
}

namespace {
// What the shell opens, it opens with the program for it: only ever given a folder that is there, or an https address.
bool shell_open(const std::wstring &what) {
  const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
  SHELLEXECUTEINFOW x{};
  x.cbSize = sizeof x;
  x.fMask = SEE_MASK_FLAG_NO_UI | SEE_MASK_NOASYNC;
  x.lpVerb = L"open";
  x.lpFile = what.c_str();
  x.nShow = SW_SHOWNORMAL;
  const bool ok = ShellExecuteExW(&x);
  if (SUCCEEDED(com)) CoUninitialize();
  return ok;
}
}  // namespace

bool open_folder(const std::string &path) {
  std::wstring w = wide(path);
  for (wchar_t &c : w)
    if (c == L'/') c = L'\\';
  const DWORD a = GetFileAttributesW(w.c_str());
  if (a == INVALID_FILE_ATTRIBUTES || !(a & FILE_ATTRIBUTE_DIRECTORY)) return false;
  if (w.back() != L'\\') w += L'\\';  // (Clips beside a Clips.exe: the folder)
  return shell_open(w);
}

bool open_url(const std::string &url) { return url.starts_with("https://") && shell_open(wide(url)); }

// ---- the log, and what a crash leaves ----

namespace {

// The place of an instruction as a debugger can find it again: "fpvdroid.exe+0x1a2b3c".
void place_of(const void *at, char *text, size_t n) {
  HMODULE module = nullptr;
  char path[MAX_PATH] = "";
  if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         static_cast<LPCSTR>(at), &module))
    GetModuleFileNameA(module, path, sizeof path);
  const char *name = strrchr(path, '\\');
  std::snprintf(
      text, n, "%s+0x%llx", name ? name + 1 : "?",
      static_cast<unsigned long long>(static_cast<const char *>(at) - reinterpret_cast<const char *>(module)));
}

void write_dump(EXCEPTION_POINTERS *e) {
  const std::wstring path = config_path() + L"\\fpvdroid.dmp";
  const HANDLE f =
      CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (f == INVALID_HANDLE_VALUE) return;
  MINIDUMP_EXCEPTION_INFORMATION info{GetCurrentThreadId(), e, FALSE};
  MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), f, MiniDumpWithThreadInfo, e ? &info : nullptr, nullptr,
                    nullptr);
  CloseHandle(f);
}

std::atomic<bool> g_crashed{false};

void log_stack(void *const *frames, int n) {
  char place[MAX_PATH + 24];
  for (int i = 0; i < n; i++) {
    place_of(frames[i], place, sizeof place);
    std::fprintf(stderr, "    %s\n", place);
  }
}

// The words of a C++ exception that nobody caught: it comes to the handler below as Windows' exception 0xe06d7363, with
// the object and a list of the types it can be caught as, at offsets from the module (the compiler's ehdata.h).
const char *words_of(const EXCEPTION_RECORD &r) {
  if (r.ExceptionCode != 0xe06d7363 || r.NumberParameters < 4 || !r.ExceptionInformation[2]) return nullptr;
  const auto base = reinterpret_cast<const char *>(r.ExceptionInformation[3]);
  const auto *thrown = reinterpret_cast<const int32_t *>(r.ExceptionInformation[2]);  // [3]: the list
  const auto *types = reinterpret_cast<const int32_t *>(base + thrown[3]);            // how many, and where each is
  for (int32_t i = 0; i < types[0]; i++) {
    const auto *type =
        reinterpret_cast<const int32_t *>(base + types[1 + i]);  // [1]: its description, [2]: where in the object
    if (strcmp(base + type[1] + 2 * sizeof(void *), ".?AVexception@std@@") == 0)
      return reinterpret_cast<const std::exception *>(r.ExceptionInformation[1] + type[2])->what();
  }
  return nullptr;
}

LONG WINAPI on_crash(EXCEPTION_POINTERS *e) {
  if (g_crashed.exchange(true)) return EXCEPTION_CONTINUE_SEARCH;  // (another thread's is being written)
  const EXCEPTION_RECORD &r = *e->ExceptionRecord;
  char place[MAX_PATH + 24];
  place_of(r.ExceptionAddress, place, sizeof place);
  std::fprintf(stderr, "crash: exception 0x%08lx at %s, thread %lu\n", r.ExceptionCode, place, GetCurrentThreadId());
  if (const char *words = words_of(r)) std::fprintf(stderr, "    nobody caught: %s\n", words);
  if (r.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r.NumberParameters >= 2)
    std::fprintf(stderr, "    %s of 0x%llx\n",
                 r.ExceptionInformation[0] == 1 ? "write"
                 : r.ExceptionInformation[0]    ? "run"
                                                : "read",
                 static_cast<unsigned long long>(r.ExceptionInformation[1]));
#if defined(_M_X64)
  // The stack from where it happened, not from in here
  CONTEXT c = *e->ContextRecord;
  void *frames[48];
  int n = 0;
  while (n < 48 && c.Rip) {
    frames[n++] = reinterpret_cast<void *>(c.Rip);
    DWORD64 base = 0, frame = 0;
    void *data = nullptr;
    if (PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(c.Rip, &base, nullptr)) {
      RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, f, &c, &data, &frame, nullptr);
    } else {
      MEMORY_BASIC_INFORMATION m;
      if (!VirtualQuery(reinterpret_cast<void *>(c.Rsp), &m, sizeof m) || m.State != MEM_COMMIT) break;
      c.Rip = *reinterpret_cast<DWORD64 *>(c.Rsp);  // a function that calls none
      c.Rsp += 8;
    }
  }
  log_stack(frames, n);
#endif
  write_dump(e);
  return EXCEPTION_CONTINUE_SEARCH;  // Windows' own report follows
}

// Kept of every C++ exception as it is thrown, for on_abort: by then it can no longer be asked for its words.
thread_local char t_thrown[200] = "";
LONG WINAPI on_throw(EXCEPTION_POINTERS *e) {
  if (const char *words = words_of(*e->ExceptionRecord)) std::snprintf(t_thrown, sizeof t_thrown, "%s", words);
  return EXCEPTION_CONTINUE_SEARCH;
}

// abort(), which is also how an exception ends that leaves a std::thread: Windows ends the process at once, past the
// handler above
void on_abort(int) {
  if (g_crashed.exchange(true)) return;
  std::fprintf(stderr, "crash: abort, thread %lu\n", GetCurrentThreadId());
  if (*t_thrown) std::fprintf(stderr, "    last thrown on this thread: %s\n", t_thrown);
  void *frames[48];
  const int n = CaptureStackBackTrace(1, 48, frames, nullptr);
  log_stack(frames, n);
  write_dump(nullptr);
}

// Everything the app and the core print goes to stderr: into the log file. A window's program has no stderr on Windows
// otherwise. FPVDROID_LOG=- leaves it alone, for a run from a terminal.
void open_log() {
  if (const char *e = std::getenv("FPVDROID_LOG"); e && std::string(e) == "-") return;
  const std::wstring path = config_path() + L"\\fpvdroid.log";
  // Where the last one cannot be put aside, another fpvDROID is writing it: this one's lines go in between.
  const bool aside = MoveFileExW(path.c_str(), (path + L".1").c_str(), MOVEFILE_REPLACE_EXISTING) ||
                     GetLastError() == ERROR_FILE_NOT_FOUND;
  if (!_wfreopen(path.c_str(), aside ? L"w" : L"a", stderr)) return;
  std::setvbuf(stderr, nullptr, _IONBF, 0);  // (what a crash cuts off is the end, which is what is wanted)
  if (_fileno(stdout) >= 0) _dup2(_fileno(stderr), _fileno(stdout));
}

}  // namespace

// ---- the process ----

void windows_dlls_only() { SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32); }

void process_starts() {
  open_log();
  SetUnhandledExceptionFilter(on_crash);
  AddVectoredExceptionHandler(1, on_throw);
  std::signal(SIGABRT, on_abort);
  ULONG guarantee = 64 << 10;  // room to say so when the stack has run out (this thread's)
  SetThreadStackGuarantee(&guarantee);

  // Windows saves power on a program whose window is hidden or behind others, or that it thinks idle: slow cores
  // (EcoQoS) and timers of 15 ms. The chip bring-up is tens of thousands of waits of a millisecond at most, and took
  // 51 s that way in place of 9 (FPV-PitScope's measurement); the stream would lose blocks.
  PROCESS_POWER_THROTTLING_STATE p{};
  p.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
  p.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED | PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
  p.StateMask = 0;  // each of them: never
  if (!SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &p, sizeof p)) {
    p.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;  // (the timers' came with Windows 11)
    if (!SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &p, sizeof p))
      std::fprintf(stderr, "platform: Windows keeps its power saving: %s\n",
                   driver::system_error(GetLastError()).c_str());
  }
  if (timeBeginPeriod(1) == TIMERR_NOERROR) std::atexit([] { timeEndPeriod(1); });
}

// The multimedia scheduler's class for a thread that has to be on time every few milliseconds. "Playback": what it is
// meant for, a picture that is played, and a step above "Games" (3 against 2 as Windows comes; the games' entry is
// also the one that tuning programs rewrite). Both are below "Pro Audio", which is left to sound.
void present_thread_starts() {
  SetThreadDescription(GetCurrentThread(), L"screen");  // (its CPU, apart from the others': a debugger, a profiler)
  DWORD task = 0;
  if (AvSetMmThreadCharacteristicsW(L"Playback", &task)) return;  // (undone when the thread ends)
  const DWORD error = GetLastError();
  const bool ok = SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
  std::fprintf(stderr, "platform: no multimedia class for the render thread (%s): highest priority %s\n",
               driver::system_error(error).c_str(), ok ? "in its place" : "refused too");
}

// A request of the process's own, which any thread may make and take back (SetThreadExecutionState is the thread's).
void keep_screen_on(bool on) {
  static std::mutex m;
  static HANDLE request = INVALID_HANDLE_VALUE;
  static bool is_on = false;
  const std::lock_guard lock(m);
  if (on == is_on) return;
  if (request == INVALID_HANDLE_VALUE) {
    wchar_t why[] = L"fpvDROID shows live video";
    REASON_CONTEXT c{};
    c.Version = POWER_REQUEST_CONTEXT_VERSION;
    c.Flags = POWER_REQUEST_CONTEXT_SIMPLE_STRING;
    c.Reason.SimpleReasonString = why;
    request = PowerCreateRequest(&c);
    if (request == INVALID_HANDLE_VALUE) return;
  }
  for (const POWER_REQUEST_TYPE what : {PowerRequestDisplayRequired, PowerRequestSystemRequired})
    on ? PowerSetRequest(request, what) : PowerClearRequest(request, what);
  is_on = on;
}

namespace {
std::wstring registry_text(const wchar_t *key, const wchar_t *value) {
  wchar_t text[256] = L"";
  DWORD bytes = sizeof text;
  if (RegGetValueW(HKEY_LOCAL_MACHINE, key, value, RRF_RT_REG_SZ, nullptr, text, &bytes) != ERROR_SUCCESS) return {};
  std::wstring s = text;
  while (!s.empty() && s.back() == L' ') s.pop_back();  // (processors' names are filled up with blanks)
  return s;
}
}  // namespace

std::string system_line() {
  constexpr wchar_t kNt[] = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
  const std::wstring build = registry_text(kNt, L"CurrentBuildNumber");
  DWORD revision = 0, bytes = sizeof revision;
  RegGetValueW(HKEY_LOCAL_MACHINE, kNt, L"UBR", RRF_RT_REG_DWORD, nullptr, &revision, &bytes);
  // (the product's name there still says Windows 10 on Windows 11)
  std::wstring s =
      (_wtoi(build.c_str()) >= 22000 ? L"Windows 11 " : L"Windows 10 ") + build + L"." + std::to_wstring(revision);
  if (const std::wstring cpu =
          registry_text(L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString");
      !cpu.empty())
    s += L", " + cpu;
  DISPLAY_DEVICEW d{};
  d.cb = sizeof d;
  std::wstring last;
  for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &d, 0); i++)
    if ((d.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) && last != d.DeviceString)
      s += L", " + (last = d.DeviceString);
  MEMORYSTATUSEX m{};
  m.dwLength = sizeof m;
  if (GlobalMemoryStatusEx(&m)) s += L", " + std::to_wstring((m.ullTotalPhys + (1ull << 29)) >> 30) + L" GB";
  return utf8(s);
}

// ---- the web ----

std::string https_get(const std::string &url, int timeout_ms) {
  if (!url.starts_with("https://")) return {};
  const std::wstring w = wide(url);
  URL_COMPONENTS u{};
  wchar_t host[256] = L"";
  u.dwStructSize = sizeof u;
  u.lpszHostName = host;
  u.dwHostNameLength = ARRAYSIZE(host);
  u.dwUrlPathLength = u.dwExtraInfoLength = static_cast<DWORD>(-1);  // (pointers into w)
  if (!WinHttpCrackUrl(w.c_str(), 0, 0, &u) || u.nScheme != INTERNET_SCHEME_HTTPS) return {};
  struct Handle {
    HINTERNET h;
    ~Handle() {
      if (h) WinHttpCloseHandle(h);
    }
  };
  const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  const Handle session{
      WinHttpOpen(L"fpvDROID", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)};
  if (!session.h || !WinHttpSetTimeouts(session.h, timeout_ms, timeout_ms, timeout_ms, timeout_ms)) return {};
  const Handle connection{WinHttpConnect(session.h, host, u.nPort, 0)};
  if (!connection.h) return {};
  const wchar_t *path = u.dwUrlPathLength + u.dwExtraInfoLength ? u.lpszUrlPath : L"/";
  // (a redirection away from https is not followed: WinHTTP's own rule)
  const Handle request{WinHttpOpenRequest(connection.h, L"GET", path, nullptr, WINHTTP_NO_REFERER,
                                          WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)};
  if (!request.h ||
      !WinHttpSendRequest(request.h, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
      !WinHttpReceiveResponse(request.h, nullptr))
    return {};
  DWORD code = 0, bytes = sizeof code;
  if (!WinHttpQueryHeaders(request.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                           WINHTTP_HEADER_NAME_BY_INDEX, &code, &bytes, WINHTTP_NO_HEADER_INDEX) ||
      code != 200)
    return {};
  std::string body;
  char part[8192];
  for (DWORD n = 0; WinHttpReadData(request.h, part, sizeof part, &n);) {
    if (n == 0) return body;
    body.append(part, n);
    if (body.size() > (4u << 20) || std::chrono::steady_clock::now() > end)
      break;  // (no release is described at such length)
  }
  return {};
}

}  // namespace kp::desk
