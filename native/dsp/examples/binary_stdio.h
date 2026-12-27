// Samples and pictures through standard input and output byte for byte. Windows takes both for text until it is told
// otherwise: it ends the input at a byte of 26, and puts a 13 before every 10 of the output.
#pragma once
#include <cstdio>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

inline void binary_stdio() {
#ifdef _WIN32
  _setmode(_fileno(stdin), _O_BINARY);
  _setmode(_fileno(stdout), _O_BINARY);
#endif
}
