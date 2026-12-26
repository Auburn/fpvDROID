// The checks of the app's rules' tests: plain, no framework. Each that fails prints its line and what it found; done()
// gives the program's exit status, which says whether any did.
#pragma once
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>
#include <type_traits>
#include <vector>

inline int g_checks = 0, g_failed = 0;

#define CHECK(c)                                                         \
  do {                                                                   \
    g_checks++;                                                          \
    if (!(c)) {                                                          \
      g_failed++;                                                        \
      std::fprintf(stderr, "%s:%d: not so: %s\n", __FILE__, __LINE__, #c); \
    }                                                                    \
  } while (0)

// got is want; both are printed where they are not the same.
#define SAME(got, want) same(__FILE__, __LINE__, #got, got, want)

template <class T>
std::string shown(const T &v) {
  if constexpr (std::is_enum_v<T>) {
    return std::to_string(static_cast<long long>(v));
  } else if constexpr (requires(std::ostream &o) { o << v; }) {
    std::ostringstream o;
    o.precision(17);
    o << std::boolalpha << v;
    return o.str();
  } else {
    return "(...)";
  }
}
template <class T>
std::string shown(const std::optional<T> &v) {
  return v ? shown(*v) : "none";
}
template <class T>
std::string shown(const std::vector<T> &v) {
  std::string s = "[";
  for (const auto &x : v) s += (s.size() > 1 ? " | " : "") + shown(static_cast<const T &>(x));
  return s + "]";
}

template <class A, class B>
void same(const char *file, int line, const char *what, const A &got, const B &want) {
  g_checks++;
  if (got == want) return;
  g_failed++;
  std::fprintf(stderr, "%s:%d: %s is\n  %s\nnot\n  %s\n", file, line, what, shown(got).c_str(), shown(want).c_str());
}

// got is within `off` of want.
#undef NEAR  // (windows.h has one)
#define NEAR(got, want, off) near_to(__FILE__, __LINE__, #got, got, want, off)
inline void near_to(const char *file, int line, const char *what, std::optional<double> got, double want, double off) {
  g_checks++;
  if (got && *got >= want - off && *got <= want + off) return;
  g_failed++;
  std::fprintf(stderr, "%s:%d: %s is %s, not %.17g\n", file, line, what, shown(got).c_str(), want);
}

// A folder of the test's own, with all that is in it. (Windows: something else may be reading a file that has just been
// written or run, a virus scanner for one, and then it cannot go for a moment.)
inline void remove_folder(const std::filesystem::path &path) {
  std::error_code e;
  for (int tries = 40; tries > 0 && std::filesystem::remove_all(path, e) == static_cast<std::uintmax_t>(-1); tries--)
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
}

inline int done(const char *program) {
  if (g_failed) std::fprintf(stderr, "%s: %d of %d checks failed\n", program, g_failed, g_checks);
  else std::printf("%s: %d checks, all good\n", program, g_checks);
  return g_failed ? 1 : 0;
}
