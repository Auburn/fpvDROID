// fpvDROID: the demodulator's angles and turns, without the maths library's slow general-purpose calls.
// MEASURED on the S25 Ultra at 5 MHz, MCS 6: atan2f, atanf, sincos and sincosf together were 60% of the receive
// thread's time (28% of the whole process), 8 to 10 ms of a 5.6 ms cycle, so the queue filled and bursts were dropped.
// These are plain C++ (no instruction of one processor), good to about 1e-7 in the result, far finer than the noise.
#pragma once

#include <cmath>
#include <complex>

namespace ar8030 {

// sin and cos of a (radians, any size a float holds exactly enough: the demodulator's are within a few turns)
inline void fast_sincos(float a, float &s, float &c) {
  constexpr float kTwoOverPi = 0.63661977236758134f;
  // pi/2 in two parts, so that a few quarter turns come off without losing the low bits
  constexpr float kHalfPiHi = 1.5703125f, kHalfPiLo = 4.83826794897e-4f;
  const float k = std::nearbyint(a * kTwoOverPi);
  const float r = (a - k * kHalfPiHi) - k * kHalfPiLo;  // |r| <= pi/4
  const float r2 = r * r;
  const float sn = r * (1.0f + r2 * (-1.0f / 6 + r2 * (1.0f / 120 + r2 * (-1.0f / 5040 + r2 * (1.0f / 362880)))));
  const float cs = 1.0f + r2 * (-0.5f + r2 * (1.0f / 24 + r2 * (-1.0f / 720 + r2 * (1.0f / 40320))));
  switch (static_cast<int>(k) & 3) {
    case 0: s = sn, c = cs; break;
    case 1: s = cs, c = -sn; break;
    case 2: s = -sn, c = -cs; break;
    default: s = -cs, c = sn; break;
  }
}

// std::polar(1, a)
inline std::complex<float> fast_turn(float a) {
  float s, c;
  fast_sincos(a, s, c);
  return {c, s};
}

// std::atan2(y, x); 0 for the origin
inline float fast_atan2(float y, float x) {
  constexpr float kPi = 3.14159265358979f, kHalfPi = 1.57079632679490f, kSixth = 0.52359877559830f;  // pi/6
  constexpr float kTan15 = 0.26794919243112f, kRoot3 = 1.73205080756888f;
  const float ax = std::fabs(x), ay = std::fabs(y);
  const float hi = ax > ay ? ax : ay, lo = ax > ay ? ay : ax;
  if (hi == 0) return 0;
  float t = lo / hi, base = 0;  // 0..1
  if (t > kTan15) t = (t * kRoot3 - 1) / (kRoot3 + t), base = kSixth;  // atan(t) = pi/6 + atan((t sqrt3 - 1) / (sqrt3 + t))
  const float t2 = t * t;
  float r = base + t * (1.0f + t2 * (-1.0f / 3 + t2 * (1.0f / 5 + t2 * (-1.0f / 7 + t2 * (1.0f / 9 + t2 * (-1.0f / 11))))));
  if (ay > ax) r = kHalfPi - r;
  if (x < 0) r = kPi - r;
  return y < 0 ? -r : r;
}

// std::arg(z)
inline float fast_arg(std::complex<float> z) { return fast_atan2(z.imag(), z.real()); }

}  // namespace ar8030
