// macOS's side of platform.h. (The adapters: bus.cpp, on every system.) Written with ARC (platform/libs.cmake).
#import <AppKit/AppKit.h>
#import <Metal/Metal.h>

#include <fcntl.h>
#include <pthread.h>
#include <sys/sysctl.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <mutex>

#include "platform/platform.h"

#if !__has_feature(objc_arc)
#error "platform_mac.mm is written for ARC: -fobjc-arc"
#endif

namespace kp::desk {

namespace {

NSString *ns(const std::string &utf8) {
  NSString *s = [NSString stringWithUTF8String:utf8.c_str()];
  return s ? s : @"";
}

std::string text(NSString *s) {
  const char *t = s.UTF8String;
  return t ? t : "";
}

}  // namespace

// ---- places ----

namespace {

// One of the user's own folders. "": this system names none.
std::string user_folder(NSSearchPathDirectory which, NSString *inside) {
  @autoreleasepool {
    NSFileManager *files = [NSFileManager defaultManager];
    NSURL *folder = [files URLsForDirectory:which inDomains:NSUserDomainMask].firstObject;
    if (!folder) return {};
    if (inside) folder = [folder URLByAppendingPathComponent:inside isDirectory:YES];
    [files createDirectoryAtURL:folder withIntermediateDirectories:YES attributes:nil error:nil];
    return text(folder.path);
  }
}

}  // namespace

std::string config_folder() {
  static const std::string path = [] {
    const char *other = std::getenv("FPVDROID_CONFIG");  // (for a trial that leaves the user's own settings alone)
    if (!other || !*other) return user_folder(NSApplicationSupportDirectory, @"fpvDROID");
    std::error_code ec;
    std::filesystem::create_directories(other, ec);
    return std::string(other);
  }();
  return path;
}
std::string log_file() { return config_folder() + "/fpvdroid.log"; }
std::string videos_folder() { return user_folder(NSMoviesDirectory, nil); }
std::string downloads_folder() { return user_folder(NSDownloadsDirectory, nil); }

// (not NSURL's "available capacity for important usage": that counts what macOS could throw away, and the recorder goes
// by what there is)
std::optional<int64_t> free_bytes(const std::string &path) {
  std::error_code ec;
  std::filesystem::path p(path);
  while (!std::filesystem::exists(p, ec) && p.has_parent_path() && p != p.parent_path()) p = p.parent_path();
  const auto space = std::filesystem::space(p, ec);
  if (ec) return std::nullopt;
  return static_cast<int64_t>(space.available);
}

bool open_folder(const std::string &path) {
  @autoreleasepool {
    BOOL folder = NO;
    if (![[NSFileManager defaultManager] fileExistsAtPath:ns(path) isDirectory:&folder] || !folder) return false;
    NSURL *url = [NSURL fileURLWithPath:ns(path) isDirectory:YES];
    NSNumber *package = nil;  // (an app is a folder too, and would be started)
    if ([url getResourceValue:&package forKey:NSURLIsPackageKey error:nil] && package.boolValue) return false;
    return [[NSWorkspace sharedWorkspace] openURL:url];
  }
}

bool open_url(const std::string &https_url) {
  if (!https_url.starts_with("https://")) return false;
  @autoreleasepool {
    NSURL *url = [NSURL URLWithString:ns(https_url)];
    return url && [[NSWorkspace sharedWorkspace] openURL:url];
  }
}

// ---- the process ----

namespace {

// An exception's words, when nobody caught it. (macOS writes its own report of every crash, the stacks of all threads
// in it, to ~/Library/Logs/DiagnosticReports; those words are not in it.)
[[noreturn]] void on_terminate() {
  if (const std::exception_ptr e = std::current_exception()) {
    try {
      std::rethrow_exception(e);
    } catch (const std::exception &x) {
      std::fprintf(stderr, "crash: nobody caught: %s\n", x.what());
    } catch (NSException *x) {
      std::fprintf(stderr, "crash: nobody caught: %s: %s\n", text(x.name).c_str(), text(x.reason).c_str());
    } catch (...) {
      std::fprintf(stderr, "crash: an exception nobody caught\n");
    }
  }
  std::abort();
}

// Everything the app and the core print goes to stderr: into the log file. An app started from the Finder has none
// otherwise. FPVDROID_LOG=- leaves it alone, for a run from a terminal.
void open_log() {
  if (const char *e = std::getenv("FPVDROID_LOG"); e && std::string(e) == "-") return;
  const std::string path = log_file();
  std::rename(path.c_str(), (path + ".1").c_str());
  const int file = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_APPEND, 0644);
  if (file < 0) return;
  dup2(file, STDERR_FILENO);
  dup2(file, STDOUT_FILENO);
  close(file);
  std::setvbuf(stdout, nullptr, _IOLBF, 0);  // (to a file it would keep its lines back, and a crash lose them)
}

}  // namespace

void process_starts() {
  open_log();
  std::set_terminate(on_terminate);
  @autoreleasepool {
    // App Nap slows down an app whose windows are hidden or covered, and puts its timers together with others'. Not
    // this one, for as long as it runs: the adapter's stream has to be read on time all the same. The Mac itself may
    // still go to sleep when nobody uses it (keep_screen_on says when not).
    static id<NSObject> activity = [[NSProcessInfo processInfo]
        beginActivityWithOptions:NSActivityUserInitiatedAllowingIdleSystemSleep | NSActivityLatencyCritical
                          reason:@"Receives live video"];
    (void)activity;  // (it lasts until it is ended, or the process is)
  }
}

// The highest class of service there is, which macOS runs on the fast cores while there is one free. Not a real-time
// thread (the time constraint policy): that is for the one that reads the USB stream, whose lateness loses samples.
// This thread runs for a fraction of each millisecond, and in the system's sharing out of time one that uses little
// goes before the decoders' threads, which are of the same class and use much; and it calls into the graphics driver,
// whose time nobody can promise.
void present_thread_starts() {
  pthread_setname_np("screen");
  if (const int rc = pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0))
    std::fprintf(stderr, "platform: the render thread's class of service was refused: %d\n", rc);
}

void keep_screen_on(bool on) {
  static std::mutex m;
  static id<NSObject> activity = nil;
  const std::lock_guard lock(m);
  if (on == (activity != nil)) return;
  @autoreleasepool {
    NSProcessInfo *process = [NSProcessInfo processInfo];
    if (on) {
      const NSActivityOptions both = NSActivityIdleDisplaySleepDisabled | NSActivityIdleSystemSleepDisabled;
      activity = [process beginActivityWithOptions:both reason:@"Shows live video"];
    } else {
      [process endActivity:activity];
      activity = nil;
    }
  }
}

namespace {

std::string sysctl_text(const char *name) {
  char s[256] = "";
  size_t n = sizeof s - 1;
  return sysctlbyname(name, s, &n, nullptr, 0) == 0 ? s : "";
}

// 0: there is no such number here
int64_t sysctl_number(const char *name) {
  int64_t v = 0;  // (one of 4 bytes fills the lower half: every Mac is little-endian)
  size_t n = sizeof v;
  return sysctlbyname(name, &v, &n, nullptr, 0) == 0 ? v : 0;
}

}  // namespace

std::string system_line() {
  const std::string cpu = sysctl_text("machdep.cpu.brand_string");  // "Apple M2 Pro"
  std::string s = "macOS " + sysctl_text("kern.osproductversion") + " (" + sysctl_text("kern.osversion") + "), " +
                  sysctl_text("hw.model") + ", " + cpu;
  const int64_t fast = sysctl_number("hw.perflevel0.physicalcpu"), slow = sysctl_number("hw.perflevel1.physicalcpu");
  if (fast > 0 && slow > 0) s += ", " + std::to_string(fast) + " + " + std::to_string(slow) + " cores";
  else s += ", " + std::to_string(sysctl_number("hw.physicalcpu")) + " cores";
  @autoreleasepool {
    if (id<MTLDevice> gpu = MTLCreateSystemDefaultDevice(); gpu && text(gpu.name) != cpu) s += ", " + text(gpu.name);
  }
  s += ", " + std::to_string((sysctl_number("hw.memsize") + (1ll << 29)) >> 30) + " GB";
  // An Intel build on Apple silicon: the decoders are far slower there
  if (sysctl_number("sysctl.proc_translated") == 1) s += ", under Rosetta";
  return s;
}

// ---- the web ----

std::string https_get(const std::string &url, int timeout_ms) {
  if (!url.starts_with("https://")) return {};
  @autoreleasepool {
    NSURL *address = [NSURL URLWithString:ns(url)];
    if (!address) return {};
    NSURLSessionConfiguration *how = [NSURLSessionConfiguration ephemeralSessionConfiguration];
    how.timeoutIntervalForRequest = timeout_ms / 1e3;
    how.timeoutIntervalForResource = timeout_ms / 1e3;
    NSURLSession *session = [NSURLSession sessionWithConfiguration:how];
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    __block NSData *body = nil;
    NSURLSessionDataTask *task =
        [session dataTaskWithURL:address
               completionHandler:^(NSData *data, NSURLResponse *answer, NSError *error) {
                 const bool ok = !error && [answer isKindOfClass:[NSHTTPURLResponse class]] &&
                                 static_cast<NSHTTPURLResponse *>(answer).statusCode == 200 &&
                                 [answer.URL.scheme isEqualToString:@"https"];  // (where it was sent on to)
                 if (ok) body = data;
                 dispatch_semaphore_signal(done);
               }];
    [task resume];
    // The session ends it at the time given, and says so; a second more, in case it should not
    const auto until = dispatch_time(DISPATCH_TIME_NOW, (static_cast<int64_t>(timeout_ms) + 1000) * NSEC_PER_MSEC);
    const bool over = dispatch_semaphore_wait(done, until) == 0;
    [session invalidateAndCancel];
    if (!over || !body) return {};
    return std::string(static_cast<const char *>(body.bytes), body.length);
  }
}

// ---- the adapter ----

// Nothing is to be set up on a Mac: no driver of the system's takes these adapters, and whoever is logged in may open
// them.
std::string set_up_adapter(const Adapter *) { return {}; }
GivenBack give_adapter_back(const Adapter *) { return {}; }
bool set_up_there() { return false; }

}  // namespace kp::desk
