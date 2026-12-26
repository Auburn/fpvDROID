// native/tools/sim_receiver.cpp at the adapter's own pace on Windows too. It asks for 80 million Gaussian numbers a
// second, which is more than a thread makes with Microsoft's library: MEASURED, a Ryzen 9 7950X busy with other work,
// 28 pictures a second came of the 60, from a stream that fell seconds behind its clock. Here they come out of a table.
// It rounds as many, and the library that a release has linked in (/MT) is slow at that too: half the pace. Here it is
// done in line. The rest is that file as it is.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include "bank_holes.h"
#include "iq_file.h"
#include "receiver.h"
#include "recording_meta.h"
#include "stream88xx.h"

namespace std {  // (where the file looks for it)
template <class T>
class normal_from_table {
public:
  normal_from_table(T mean, T deviation) : _t(1 << 16) {
    mt19937 rng(7);
    normal_distribution<T> n(mean, deviation);
    for (T &v : _t) v = n(rng);
  }
  template <class Rng>
  T operator()(Rng &) {
    _x ^= _x << 13, _x ^= _x >> 17, _x ^= _x << 5;
    return _t[_x >> 16];
  }

private:
  vector<T> _t;
  uint32_t _x = 88172645;
};
template <class T>
long lround_in_line(T v) {
  return static_cast<long>(v < 0 ? v - T(0.5) : v + T(0.5));
}
}  // namespace std
#define normal_distribution normal_from_table
#define lround lround_in_line
#include "sim_receiver.cpp"
#undef lround  // (tests have this file in them)
#undef normal_distribution
