// Linux: whether the adapters can be opened, and the set-up script run by root (linux/fpvdroid-setup-adapter).
#include <sys/stat.h>
#include <sys/vfs.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "app/text.h"
#include "platform/bus.h"
#include "platform/platform_linux.h"
#include "platform/program_name.h"

namespace kp::desk {

namespace fs = std::filesystem;

namespace {

int number_in(const fs::path &file) {
  std::ifstream f(file);
  int n = -1;
  f >> n;
  return n;
}

// Whether a process (its folder in /proc) has this file open. Not so either where it may not be looked into: another
// user's, or one that has closed itself to others.
bool has_open(const fs::path &process, const std::string &node) {
  std::error_code ec;
  for (fs::directory_iterator e(process / "fd", ec), end; !ec && e != end; e.increment(ec)) {
    std::error_code gone;
    if (fs::read_symlink(e->path(), gone) == node) return true;
  }
  return false;
}

// Its node: "/dev/bus/usb/002/017"
std::string node_of(const Adapter &a, const std::string &sys, const std::string &dev) {
  char node[32];
  std::snprintf(node, sizeof node, "/bus/usb/%03d/%03d", a.bus,
                number_in(fs::path(sys) / "bus/usb/devices" / (std::to_string(a.bus) + "-" + a.port) / "devnum"));
  return dev + node;
}

}  // namespace

// What the kernel says of the device's interfaces in sysfs, and the rights on its node: neither opens it.
void find_access(std::vector<Adapter> &adapters, const std::string &sys, const std::string &dev) {
  for (Adapter &a : adapters) {
    const std::string name = std::to_string(a.bus) + "-" + a.port;  // "2-1.4"
    const fs::path device = fs::path(sys) / "bus/usb/devices" / name;
    const std::string node = node_of(a, sys, dev);
    std::error_code ec;
    for (const auto &e : fs::directory_iterator(device, ec)) {
      if (!e.path().filename().string().starts_with(name + ":")) continue;  // its interfaces: "2-1.4:1.0"
      std::error_code none;
      const std::string driver = fs::read_symlink(e.path() / "driver", none).filename();
      if (!driver.empty()) a.driver = driver;
    }
    if (a.driver == "usbfs") {  // a program has it, by libusb: this one, or another
      if (!has_open("/proc/self", node)) a.access = Adapter::Access::Busy;
    } else if (!a.driver.empty()) {
      a.access = Adapter::Access::WrongDriver;
    } else if (access(node.c_str(), R_OK | W_OK) != 0) {
      a.access = Adapter::Access::Denied;
    }
  }
}

void find_access(std::vector<Adapter> &adapters) { find_access(adapters, "/sys", "/dev"); }

// Only the user's own programs can be looked into.
std::string who_has(const Adapter &a, const std::string &sys, const std::string &dev) {
  const std::string node = node_of(a, sys, dev), me = std::to_string(getpid());
  std::error_code ec;
  for (fs::directory_iterator p("/proc", ec), end; !ec && p != end; p.increment(ec)) {
    const std::string pid = p->path().filename();
    if (pid.find_first_not_of("0123456789") != pid.npos || pid == me || !has_open(p->path(), node)) continue;
    return program_name(std::stoul(pid));
  }
  return {};
}
std::string who_has(const Adapter &a) { return who_has(a, "/sys", "/dev"); }

// ---- set up ----

namespace {

// Whether nobody but root can have put anything in this file, or another in its place. Not so on a FUSE file system,
// whatever it says of its files: it is what the user's own program makes of it (an AppImage), and root cannot read it.
bool roots_own(const fs::path &file) {
  constexpr long kFuse = 0x65735546;
  struct statfs s;
  if (statfs(file.c_str(), &s) != 0 || static_cast<long>(s.f_type) == kFuse) return false;
  for (fs::path p = file; !p.empty(); p = p.parent_path()) {
    struct stat st;
    if (stat(p.c_str(), &st) != 0 || st.st_uid != 0 || (st.st_mode & (S_IWGRP | S_IWOTH))) return false;
    if (p == p.root_path()) return true;
  }
  return false;
}

std::string run_setup(const char *verb) {
  std::error_code ec;
  const fs::path here = fs::read_symlink("/proc/self/exe", ec).parent_path();
  std::vector<std::string> argv;
  // beside the program (a build folder), or where a package and an AppImage have it: bin/fpvdroid, lib/fpvdroid/
  for (const fs::path &p : {here / "fpvdroid-setup-adapter", here / "../lib/fpvdroid/fpvdroid-setup-adapter"})
    if (argv.empty()) argv = setup_command(p, verb);
  if (argv.empty()) return tr(Txt::setup_files_missing);
  constexpr char kPkexec[] = "/usr/bin/pkexec";
  if (access(kPkexec, X_OK) != 0) return tr(Txt::setup_cannot_ask);
  argv.insert(argv.begin(), kPkexec);
  const ChildRun r = run_child(argv, 300000);  // (the password is asked for meanwhile)
  // (into the log: what it did, which the user is only told of where something is left to do)
  if (r.ended)
    std::fprintf(stderr, "platform: fpvdroid-setup-adapter %s ended with %d:\n%s%s", verb, r.code, r.out.c_str(),
                 r.err.c_str());
  return setup_outcome(r);
}

}  // namespace

std::vector<std::string> setup_command(const std::string &script, const std::string &verb) {
  std::error_code ec;
  const fs::path real = fs::canonical(script, ec);
  if (ec) return {};
  if (roots_own(real)) return {real, verb};
  // Handed over as a text, no other program of the user's can put something else in its place while the password is
  // asked for
  std::ifstream f(real);
  std::stringstream text;
  text << f.rdbuf();
  if (text.str().empty()) return {};
  return {"/bin/sh", "-c", text.str(), "fpvdroid-setup-adapter", verb};
}

std::string setup_outcome(const ChildRun &r) {
  if (!r.started) return tr(Txt::setup_cannot_ask);
  if (!r.ended) return tr(Txt::setup_too_long);
  if (r.code == 0) return {};
  if (r.code == kRestartNeeded) return tr(Txt::setup_restart);
  if (r.code == 126) return tr(Txt::setup_refused);     // pkexec's: the question was closed
  if (r.code == 127) return tr(Txt::setup_cannot_ask);  // pkexec's: nobody to ask, or no right to
  std::istringstream lines(r.err);
  std::string last;
  for (std::string l; std::getline(lines, l);)
    if (!l.empty()) last = l;
  return last.empty() ? "fpvdroid-setup-adapter: " + std::to_string(r.code) : last;
}

std::string set_up_adapter(const Adapter *) { return run_setup("install"); }
GivenBack give_adapter_back(const Adapter *) { return {.failed = run_setup("remove")}; }  // (it never needs a restart)

bool set_up_there() {
  std::error_code ec;
  return fs::exists("/etc/udev/rules.d/70-fpvdroid.rules", ec);  // (the script's `rule`)
}

}  // namespace kp::desk
