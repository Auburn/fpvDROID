// kp_placement_tests: where the radio's threads run, the rules that need no phone (ctest: "placement"). Plain
// checks, as in radio_tests.cpp.
#include <cstdio>
#include <vector>

#include "thread_placement.h"

using namespace kp;

static int g_checks = 0, g_failed = 0;
#define CHECK(c)                                                                  \
  do {                                                                            \
    g_checks++;                                                                   \
    if (!(c)) {                                                                   \
      g_failed++;                                                                 \
      std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c);  \
    }                                                                             \
  } while (0)

using Cores = std::vector<int>;

// The cores KP_STREAM_CPUS can name, on the chips at hand.
static void cores_by_name() {
  // a Pixel 8 Pro: four little cores, four middle ones, one prime core
  const std::vector<long> pixel = {250, 250, 250, 250, 891, 891, 891, 891, 1024};
  CHECK(cores_named(pixel, "fast") == Cores({4, 5, 6, 7, 8}));
  CHECK(cores_named(pixel, "fastest") == Cores({8}));
  CHECK(cores_named(pixel, "others") == Cores({4, 5, 6, 7}));
  // an LG G7: four slow cores and four fast ones alike, so no fastest, and the others are the fast ones
  const std::vector<long> g7 = {1766400, 1766400, 1766400, 1766400, 2803200, 2803200, 2803200, 2803200};
  CHECK(cores_named(g7, "fast") == Cores({4, 5, 6, 7}));
  CHECK(cores_named(g7, "fastest").empty());
  CHECK(cores_named(g7, "others") == Cores({4, 5, 6, 7}));
  // the fastest core need not be the last
  CHECK(cores_named({1024, 600, 600, 300, 300}, "fastest") == Cores({0}));
  CHECK(cores_named({1024, 600, 600, 300, 300}, "others") == Cores({1, 2}));
  // cores all alike, one fast core only, nothing readable: none, whatever the name
  for (const char *name : {"fast", "fastest", "others"}) {
    CHECK(cores_named({1024, 1024, 1024, 1024}, name).empty());
    CHECK(cores_named({300, 300, 300, 1024}, name).empty());
    CHECK(cores_named({}, name).empty());
    CHECK(cores_named({-1, -1, -1, -1}, name).empty());
  }
  // and no cores by any other name: the thread is left to the OS
  for (const char *name : {"", "0", "1", "all", "Fast", "fast ", "4,5,6,7"}) CHECK(cores_named(pixel, name).empty());
}

int main() {
  cores_by_name();
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
