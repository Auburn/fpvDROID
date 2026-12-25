// For the test programs whose log would bury what they say: stderr put away, unless the environment asks to see it.
#pragma once
#include <cstdio>
#include <cstdlib>

// False: it could not be put away. `unless`: the variable that keeps it.
inline bool quiet(const char *unless) {
#ifdef _WIN32
  const char *const nowhere = "NUL";
#else
  const char *const nowhere = "/dev/null";
#endif
  return std::getenv(unless) || std::freopen(nowhere, "w", stderr);
}
