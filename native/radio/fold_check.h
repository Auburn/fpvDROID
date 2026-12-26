// fpvDROID radio: ghosts of a strong transmitter that an adapter's filter lets fold into its span. The MT7921AU's does
// at 40 MS/s: a VTX 33 MHz from the step's centre, outside the span, is seen in it 40 MHz from where it is. MEASURED (an
// EDUP AX3000, 2026-12-26): a VTX at 5863 MHz also came as a video at 5821, 9 and 24 dB weaker.
//
// Another VTX may well be there (F7 and F5 are 40 MHz apart). What tells them apart is a second step with the place in
// its span: the ghost depends on how far the transmitter is from the step's centre, where a VTX of its own is seen as
// strong. So a pilot is taken as a ghost only if a step further from the stronger one had the place in view, and had
// nothing there or much less.
//
// The DSP thread's alone; plain values in and out.
#pragma once
#include <cmath>
#include <vector>

#include "spectrum.h"

namespace kp {

class FoldCheck {
public:
  static constexpr double kNearHz = 3e6;   // the filter's slope moves a ghost's middle by up to 2 MHz
  static constexpr float kWeakerDb = 6;    // under the transmitter; and in the further step under the nearer one
  static constexpr float kCutDb = 4;
  static constexpr double kFurtherHz = 5e6;
  static constexpr double kInViewHz = 2e6; // a place this far inside a step's edge would have been seen

  void start() { _steps.clear(); }
  // A step as it was taken: its hardware centre, what was found in it (relative to that), and what it sees (+-).
  void step(double centre_hz, const std::vector<Hump> &whole, const std::vector<CutSignal> &cut, double edge_hz);
  // The signal at p_hz is the one at of_hz, folded at fs.
  bool ghost(double p_hz, float p_db, double of_hz, float of_db, double fs) const;

private:
  struct Seen {
    double f0, f1;
    float snr_db;
  };
  struct Step {
    double centre, edge;
    std::vector<Seen> seen;
  };
  std::vector<Step> _steps;
};

}  // namespace kp
