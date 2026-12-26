// platform/platform_mac.mm: the places, what is refused, the log. In a home folder of the test's own (CoreFoundation
// takes CFFIXED_USER_HOME for it); where that is not taken, the log, which would be the user's, is left alone.
#import <Foundation/Foundation.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <unistd.h>

#include "checks.h"
#include "platform/platform.h"

using namespace kp::desk;
namespace fs = std::filesystem;

int main() {
  const fs::path home = fs::temp_directory_path() / ("fpvdroid-test-" + std::to_string(getpid()));
  fs::create_directories(home);
  setenv("CFFIXED_USER_HOME", home.c_str(), 1);
  unsetenv("FPVDROID_CONFIG");
  const std::string config = config_folder();
  const bool ours = config.starts_with(home.string()) || config.starts_with("/private" + home.string());

  for (const std::string &folder : {config, videos_folder(), downloads_folder()}) {
    CHECK(folder.starts_with("/") && !folder.ends_with("/"));
    CHECK(!ours || fs::is_directory(folder));
  }
  CHECK(config.ends_with("/Library/Application Support/fpvDROID"));
  CHECK(log_file().starts_with(config + "/"));

  // of a folder that is still to be made: its disk's
  const auto here = free_bytes(home.string()), there = free_bytes(home.string() + "/not/yet");
  CHECK(here && *here > 0 && there && *there > 0);

  CHECK(!open_folder(home.string() + "/none"));
  fs::create_directories(home / "An.app");
  CHECK(!open_folder((home / "An.app").string()));  // it would be started
  CHECK(!open_url("http://example.com/") && !open_url("file:///"));

  SAME(https_get("http://example.com/", 1000), std::string());
  const auto t = std::chrono::steady_clock::now();
  SAME(https_get("https://127.0.0.1:9/", 1000), std::string());  // nobody answers there
  CHECK(std::chrono::steady_clock::now() - t < std::chrono::seconds(4));

  const std::string line = system_line();
  std::printf("%s\n", line.c_str());
  CHECK(line.starts_with("macOS 1") || line.starts_with("macOS 2"));
  CHECK(line.find(", ,") == std::string::npos && line.find("()") == std::string::npos);
  CHECK(line.ends_with(" GB") || line.ends_with(" GB, under Rosetta"));  // (this test's Intel half, on Apple silicon)

  keep_screen_on(true), keep_screen_on(true), keep_screen_on(false), keep_screen_on(false);
  present_thread_starts();

  if (ours) {
    unsetenv("FPVDROID_LOG");
    const int out = dup(STDOUT_FILENO), err = dup(STDERR_FILENO);
    std::ofstream(log_file()) << "the run before\n";
    std::fflush(stdout);  // (what was said until now would go into the log)
    process_starts();
    std::fprintf(stderr, "a line to stderr\n");
    std::printf("a line to stdout\n");
    std::ostringstream now, before;
    now << std::ifstream(log_file()).rdbuf();
    before << std::ifstream(log_file() + ".1").rdbuf();
    dup2(out, STDOUT_FILENO), dup2(err, STDERR_FILENO);
    SAME(now.str(), std::string("a line to stderr\na line to stdout\n"));
    SAME(before.str(), std::string("the run before\n"));
  } else {
    std::printf("the home folder is the user's: the log is not tried\n");
  }
  std::error_code ec;
  fs::remove_all(home, ec);
  return done("platform_mac_tests");
}
