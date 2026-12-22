// fpvDROID radio: M2M4, the estimate of signal and noise the two-antenna combiner's select mode goes by (combine.h).
//
// An FM carrier has a constant envelope and noise has not, so a path's carrier power S and noise power N can be
// told apart by the 2nd and 4th moments of its samples (M2 and M4: the means of |x|^2 and |x|^4, the DC taken out
// first). On Gaussian noise
//     M2 = S + N   and   M4 = S^2 + 4 S N + 2 N^2,   so   S = sqrt(2 M2^2 - M4),
// which is M2M4 as it is known and as Play RX has it.
#pragma once
#include <algorithm>
#include <cmath>

namespace kp {

// The carrier's power in a path of moments m2 and m4. None (0) where the path's kurtosis (m4 / m2^2) is 2 or more, and
// never more than m2.
inline double m2m4_signal(double m2, double m4) { return std::min(std::sqrt(std::max(0.0, 2 * m2 * m2 - m4)), m2); }

}  // namespace kp
