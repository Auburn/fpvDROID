// Linux's side of platform.h, but for the adapters (adapters_linux.cpp).
#include "platform/platform_linux.h"

#include <dlfcn.h>
#include <execinfo.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <pwd.h>
#include <signal.h>
#include <spawn.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <thread>

#include "platform/dbus_linux.h"

namespace kp::desk {

namespace fs = std::filesystem;
using clock_type = std::chrono::steady_clock;

// ---- places ----

namespace {

std::string env(const char *name) {
  const char *v = std::getenv(name);
  return v ? v : "";
}

std::string home() {
  if (std::string h = env("HOME"); !h.empty()) return h;
  const passwd *p = getpwuid(getuid());
  return p && p->pw_dir ? p->pw_dir : "/";
}

std::string read_file(const std::string &path) {
  std::ifstream f(path);
  std::stringstream s;
  s << f.rdbuf();
  return s.str();
}

std::string config_home() {  // (a relative path there is to be ignored: the XDG rules)
  const std::string x = env("XDG_CONFIG_HOME");
  return x.starts_with("/") ? x : home() + "/.config";
}

std::string made(const std::string &path) {
  std::error_code ec;
  fs::create_directories(path, ec);
  return path;
}

std::string named_folder(const char *xdg, const char *usual) {
  std::string s = user_dir(read_file(config_home() + "/user-dirs.dirs"), xdg, home());
  if (s.empty()) s = home() + "/" + usual;
  return made(s);
}

}  // namespace

std::string user_dir(const std::string &text, const std::string &name, const std::string &home) {
  std::istringstream lines(text);
  std::string found;
  for (std::string line; std::getline(lines, line);) {
    const size_t start = line.find_first_not_of(" \t");
    if (start == std::string::npos || line.compare(start, name.size() + 2, name + "=\"") != 0) continue;
    std::string s;
    for (size_t i = start + name.size() + 2; i < line.size() && line[i] != '"'; i++) {
      if (line[i] == '\\' && i + 1 < line.size()) i++;
      s += line[i];
    }
    if (s.starts_with("$HOME")) s = home + s.substr(5);
    while (s.size() > 1 && s.back() == '/') s.pop_back();
    if (s.starts_with("/")) found = s;
  }
  return found == home ? "" : found;  // (the home folder itself: how one says there is no such folder)
}

std::string config_folder() {
  static const std::string path = made(config_home() + "/fpvDROID");
  return path;
}
std::string log_file() { return config_folder() + "/fpvdroid.log"; }
std::string videos_folder() { return named_folder("XDG_VIDEOS_DIR", "Videos"); }
std::string downloads_folder() { return named_folder("XDG_DOWNLOAD_DIR", "Downloads"); }

std::optional<int64_t> free_bytes(const std::string &path) {
  std::error_code ec;
  fs::path p(path);
  while (!fs::exists(p, ec) && p.has_parent_path() && p != p.parent_path()) p = p.parent_path();
  struct statvfs s;
  if (p.empty() || statvfs(p.c_str(), &s) != 0) return std::nullopt;
  return static_cast<int64_t>(s.f_bavail) * static_cast<int64_t>(s.f_frsize);
}

// ---- other programs ----

namespace {

// Starts it. out, err: the ends its output is written to (-1: nowhere).
pid_t spawn(const std::vector<std::string> &argv, int out, int err) {
  std::vector<char *> args;
  for (const std::string &a : argv) args.push_back(const_cast<char *>(a.c_str()));
  args.push_back(nullptr);
  // An AppImage's start script points the loader at the libraries inside it: the system's own programs are to have
  // theirs
  std::vector<char *> vars;
  for (char **v = environ; *v; v++)
    if (std::strncmp(*v, "LD_LIBRARY_PATH=", 16) != 0 || env("APPDIR").empty()) vars.push_back(*v);
  vars.push_back(nullptr);
  posix_spawn_file_actions_t files;
  posix_spawn_file_actions_init(&files);
  posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0);
  for (const auto &[fd, to] : {std::pair{1, out}, std::pair{2, err}})
    to < 0 ? posix_spawn_file_actions_addopen(&files, fd, "/dev/null", O_WRONLY, 0)
           : posix_spawn_file_actions_adddup2(&files, to, fd);
  // This app's threads and handlers are not the other program's affair
  posix_spawnattr_t attr;
  posix_spawnattr_init(&attr);
  sigset_t none, usual;
  sigemptyset(&none);
  sigemptyset(&usual);
  sigaddset(&usual, SIGPIPE);
  posix_spawnattr_setsigmask(&attr, &none);
  posix_spawnattr_setsigdefault(&attr, &usual);
  posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
  pid_t pid = -1;
  const int rc = posix_spawnp(&pid, args[0], &files, &attr, args.data(), vars.data());
  posix_spawnattr_destroy(&attr);
  posix_spawn_file_actions_destroy(&files);
  return rc == 0 ? pid : -1;
}

int exit_code(int status) { return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status); }

// The desktop's program for it. True unless it says soon that it could not.
bool desktop_open(const std::string &what) {
  const pid_t pid = spawn({"xdg-open", what}, -1, -1);
  if (pid < 0) return false;
  for (int i = 0; i < 50; i++) {  // (some of them stay until the window they opened is closed)
    int status = 0;
    if (waitpid(pid, &status, WNOHANG) == pid) return exit_code(status) == 0;
    usleep(10000);
  }
  std::thread([pid] { waitpid(pid, nullptr, 0); }).detach();
  return true;
}

}  // namespace

ChildRun run_child(const std::vector<std::string> &argv, int timeout_ms) {
  ChildRun r;
  int out[2], err[2];
  if (pipe2(out, O_CLOEXEC) != 0) return r;
  if (pipe2(err, O_CLOEXEC) != 0) {
    close(out[0]);
    close(out[1]);
    return r;
  }
  const pid_t pid = spawn(argv, out[1], err[1]);
  close(out[1]);
  close(err[1]);
  r.started = pid > 0;
  const auto end = clock_type::now() + std::chrono::milliseconds(timeout_ms);
  const auto left = [&] {
    return static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(end - clock_type::now()).count());
  };
  pollfd p[2] = {{out[0], POLLIN, 0}, {err[0], POLLIN, 0}};
  std::string *into[2] = {&r.out, &r.err};
  const auto take = [&](int wait_ms) {  // true: something came
    bool any = false;
    if (poll(p, 2, wait_ms) <= 0) return false;
    for (int i = 0; i < 2; i++) {
      if (p[i].fd < 0 || !p[i].revents) continue;
      char part[8192];
      const ssize_t n = read(p[i].fd, part, sizeof part);
      if (n > 0) into[i]->append(part, static_cast<size_t>(n));
      if (n > 0) any = true;
      if (n == 0 || (n < 0 && errno != EINTR)) p[i].fd = -1;
    }
    return any;
  };
  // Until it has ended, not until its output has: a program it left in the background may hold that open.
  int status = 0;
  while (r.started && !r.ended && left() > 0) {
    if (!take(std::clamp(left(), 0, 20))) r.ended = waitpid(pid, &status, WNOHANG) == pid;
  }
  while (r.ended && take(0)) {  // what it wrote last
  }
  if (r.ended) {
    r.code = exit_code(status);
  } else if (r.started) {
    kill(pid, SIGTERM);  // (one that has root's rights by now does not heed it, and is left to end by itself)
    std::thread([pid] { waitpid(pid, nullptr, 0); }).detach();
  }
  close(out[0]);
  close(err[0]);
  return r;
}

bool open_folder(const std::string &path) {
  std::error_code ec;
  return path.starts_with("/") && fs::is_directory(path, ec) && desktop_open(path);
}

bool open_url(const std::string &url) { return url.starts_with("https://") && desktop_open(url); }

// ---- the log, and what a crash leaves ----

namespace {

void on_crash(int sig, siginfo_t *info, void *) {
  char line[96];
  const int n = std::snprintf(line, sizeof line, "crash: signal %d at %p, thread %d\n", sig,
                              info ? info->si_addr : nullptr, gettid());
  (void)!write(2, line, static_cast<size_t>(n));
  void *frames[48];
  backtrace_symbols_fd(frames, backtrace(frames, 48), 2);
  signal(sig, SIG_DFL);  // the system's own report (a core file) follows
  raise(sig);
}

[[noreturn]] void on_terminate() {
  if (const std::exception_ptr e = std::current_exception()) {
    try {
      std::rethrow_exception(e);
    } catch (const std::exception &x) {
      std::fprintf(stderr, "crash: nobody caught: %s\n", x.what());
    } catch (...) {
      std::fprintf(stderr, "crash: an exception nobody caught\n");
    }
  }
  std::abort();
}

// Everything the app and the core print goes to stderr: into the log file. FPVDROID_LOG=- leaves it where it goes, for
// a run from a terminal.
void open_log() {
  if (env("FPVDROID_LOG") == "-") return;
  const std::string path = log_file();
  std::rename(path.c_str(), (path + ".1").c_str());
  const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
  if (fd < 0) return;
  std::fflush(stdout);
  dup2(fd, 2);
  dup2(fd, 1);
  close(fd);
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
}

}  // namespace

// ---- the process ----

void process_starts() {
  open_log();
  std::set_terminate(on_terminate);
  void *first[1];
  backtrace(first, 1);  // (loads what it needs now: not in a handler)
  static char stack[64 << 10];
  const stack_t s{stack, 0, sizeof stack};
  sigaltstack(&s, nullptr);  // (this thread's: room to say so when its own has run out)
  struct sigaction a{};
  a.sa_sigaction = on_crash;
  a.sa_flags = SA_SIGINFO | SA_ONSTACK;
  for (const int sig : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT}) sigaction(sig, &a, nullptr);
  signal(SIGPIPE, SIG_IGN);
  signal(SIGCHLD, SIG_DFL);  // (left ignored by the program that started this one, it takes away how a child ended)
  // Waits end when they are due, not up to 50 us later; threads take it over from the one that starts them
  prctl(PR_SET_TIMERSLACK, 1UL);
}

bool ask_realtime_kit(int nice) {
  const auto bus = DBus::open();
  return bus &&
         bus->call("org.freedesktop.RealtimeKit1", "/org/freedesktop/RealtimeKit1", "org.freedesktop.RealtimeKit1",
                   "MakeThreadHighPriority", {static_cast<uint64_t>(gettid()), static_cast<int32_t>(nice)});
}

void present_thread_starts() {
  pthread_setname_np(pthread_self(), "screen");  // (its CPU, apart from the others': top -H)
  constexpr int kNice = -10;
  const id_t me = static_cast<id_t>(gettid());
  if (setpriority(PRIO_PROCESS, me, kNice) == 0 || ask_realtime_kit(kNice)) return;
  std::fprintf(stderr,
               "platform: the render thread stays at the usual priority: this user may not raise it, and there is "
               "no RealtimeKit to ask\n");
}

void keep_screen_on(bool) {}  // the window's here: shell/app_window.cpp hold_screen()

std::string system_line() {
  std::string name = "Linux";
  std::istringstream release(read_file("/etc/os-release"));
  for (std::string l; std::getline(release, l);)
    if (l.starts_with("PRETTY_NAME=")) {
      name = l.substr(12);
      std::erase(name, '"');
    }
  utsname u{};
  if (uname(&u) == 0) name += std::string(", kernel ") + u.release + " " + u.machine;
  if (const std::string desktop = env("XDG_CURRENT_DESKTOP") + " " + env("XDG_SESSION_TYPE"); desktop != " ")
    name += ", " + desktop;
  std::istringstream cpu(read_file("/proc/cpuinfo"));
  for (std::string l; std::getline(cpu, l);)
    if (l.starts_with("model name")) {
      name += ", " + l.substr(std::min(l.find(": ") + 2, l.size()));
      break;
    }
  // The graphics cards by their kernel drivers and ids: their names are in a table that is not always there
  std::error_code ec;
  std::set<std::string> cards;
  for (const auto &e : fs::directory_iterator("/sys/class/drm", ec)) {
    const std::string card = e.path().filename();
    if (!card.starts_with("card") || card.find('-') != std::string::npos) continue;
    std::string ids = read_file(e.path() / "device/vendor") + ":" + read_file(e.path() / "device/device");
    std::erase(ids, '\n');
    const std::string driver = fs::read_symlink(e.path() / "device/driver", ec).filename();
    if (!driver.empty()) cards.insert(driver + (ids == ":" ? "" : " " + ids));
  }
  for (const std::string &c : cards) name += ", " + c;
  return name;
}

// ---- the web ----

namespace {

// libcurl, where the system has it. Its options by their numbers in curl.h, which are fixed for good.
bool curl_library(const std::string &url, int timeout_ms, std::string *body) {
  using Init = void *(*)();
  using SetOpt = int (*)(void *, int, ...);
  using Perform = int (*)(void *);
  using Cleanup = void (*)(void *);
  static void *const h = [] {
    for (const char *name : {"libcurl.so.4", "libcurl-gnutls.so.4"})
      if (void *l = dlopen(name, RTLD_NOW | RTLD_LOCAL)) return l;
    return static_cast<void *>(nullptr);
  }();
  if (!h) return false;
  const auto init = reinterpret_cast<Init>(dlsym(h, "curl_easy_init"));
  const auto set = reinterpret_cast<SetOpt>(dlsym(h, "curl_easy_setopt"));
  const auto perform = reinterpret_cast<Perform>(dlsym(h, "curl_easy_perform"));
  const auto cleanup = reinterpret_cast<Cleanup>(dlsym(h, "curl_easy_cleanup"));
  void *c = init && set && perform && cleanup ? init() : nullptr;
  if (!c) return false;
  constexpr long kHttps = 2;  // CURLPROTO_HTTPS: nowhere else, by a redirection neither
  const auto take = +[](char *data, size_t size, size_t n, void *to) -> size_t {
    std::string &s = *static_cast<std::string *>(to);
    if (s.size() + size * n > (4u << 20)) return 0;
    s.append(data, size * n);
    return size * n;
  };
  bool ok = set(c, 10002 /* URL */, url.c_str()) == 0 && set(c, 181 /* PROTOCOLS */, kHttps) == 0 &&
            set(c, 182 /* REDIR_PROTOCOLS */, kHttps) == 0 && set(c, 52 /* FOLLOWLOCATION */, 1L) == 0 &&
            set(c, 68 /* MAXREDIRS */, 5L) == 0 && set(c, 45 /* FAILONERROR */, 1L) == 0 &&
            set(c, 99 /* NOSIGNAL */, 1L) == 0 && set(c, 155 /* TIMEOUT_MS */, static_cast<long>(timeout_ms)) == 0 &&
            set(c, 10018 /* USERAGENT */, "fpvDROID") == 0 && set(c, 20011 /* WRITEFUNCTION */, take) == 0 &&
            set(c, 10001 /* WRITEDATA */, body) == 0;
  ok = ok && perform(c) == 0;
  cleanup(c);
  if (!ok) body->clear();
  return true;
}

}  // namespace

std::string https_get(const std::string &url, int timeout_ms) {
  if (!url.starts_with("https://")) return {};
  std::string body;
  if (curl_library(url, timeout_ms, &body)) return body;
  char seconds[24];
  std::snprintf(seconds, sizeof seconds, "%d.%03d", timeout_ms / 1000, timeout_ms % 1000);
  const ChildRun r =
      run_child({"curl", "--fail", "--silent", "--location", "--proto", "=https", "--proto-redir", "=https",
                 "--max-time", seconds, "--max-filesize", "4194304", "--user-agent", "fpvDROID", "--", url},
                timeout_ms + 500);
  return r.ended && r.code == 0 ? r.out : "";
}

}  // namespace kp::desk
