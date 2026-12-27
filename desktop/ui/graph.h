// fpvDROID desktop: the Spectrum tab's graph: the spectrum over a plan's span, the plan's channels marked under it (in use:
// lit; the one watched: white), the stretch being swept now shaded, each Wi-Fi network and ELRS link a span of its own,
// named at the top, and each channel an ELRS link was caught on a tick at the foot. The Android app's SpectrumView.kt,
// with what a mouse adds: the frequency and level under the pointer, and which channel a click there would pick.
#pragma once
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "app/channels.h"
#include "widgets.h"

namespace kp::desk::pages {

struct Graph {
  const Spectrum *spectrum = nullptr;  // null: nothing has been seen
  const Plan *plan = nullptr;
  std::vector<OnAir> air;              // on_air() of it, and wifi_in()
  std::vector<AirSignal> wifi;
  std::vector<AirSignal> links;        // the ELRS links in the span: drawn as the networks are, in their own colour
  double chosen_mhz = 0;               // the channel being watched, if it is one of the plan's (0: none)
  double sweep_mhz = 0, sweep_width_mhz = 0;  // the stretch being swept now (0: none)
  std::string empty;                   // said in the middle while there is nothing to draw

  // What was clicked: on the names the channel under the pointer; on the plot the carrier nearest it, if one is near.
  std::optional<Spot> draw(const ui::Box &at) const;

private:
  struct Name {
    Marker marker;
    float x = 0, half = 0;  // where, and half its width
    int row = 0;
  };
  bool lit(const Marker &m) const;
  std::vector<Marker> shown() const;
};

// Rows for labels laid left to right, each centred on its x (first) and half wide as given (second): the first row in which
// it does not come within `gap` of the label before it; with room in none, the one that ends soonest.
std::vector<int> label_rows(const std::vector<std::pair<float, float>> &labels, float gap, int rows);

}  // namespace kp::desk::pages
