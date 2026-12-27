// fpvDROID desktop: the channels: the analog bands', HDZero's and DJI's, what the Spectrum tab marks of them, and what
// picking something there tunes. The Android app's Channels (Settings.kt) and Plans.kt. The analog and HDZero
// frequencies are native/dsp/spectrum.h's; DJI's are nobody else's to know.
#pragma once
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "settings.h"
#include "state.h"

namespace kp::desk {

// ---- analog ----
struct Channel {
  char band = 0;  // 'R'
  int number = 0, mhz = 0;
  std::string name() const { return band + std::to_string(number); }
  bool operator==(const Channel &) const = default;
};
struct Band {
  char letter;
  const char *title;
};
// In the order the picker shows them: Raceband first, by far the most common.
inline constexpr Band kBands[] = {{'R', "Raceband"}, {'F', "Fatshark"}, {'A', "Boscam A"},
                                  {'B', "Boscam B"}, {'E', "Boscam E"}, {'L', "Lowband"}};
// A signal within this of a channel's frequency is on that channel (VTXs are a few MHz out at worst).
inline constexpr double kSameChannelMhz = 4.0;

int band_index(char band);                        // in kBands (0 for a letter that is none's)
const std::vector<Channel> &channels(char band);  // its eight, by number (none for a letter that is none's)
std::optional<Channel> channel_named(std::string_view name);  // "R4", "r4"
// The channel a frequency belongs to: the nearest within max_off MHz. `prefer`, a band, wins a tie (F8 and R7 share
// 5880), then the picker's order does.
std::optional<Channel> nearest_channel(double mhz, char prefer = 0, double max_off = 6.0);

// ---- what the Spectrum tab marks ----
// A channel it marks: an analog one (`channel`, which tuning it watches), or a digital system's (none: there is no
// picture to be had from it but HDZero's, which pick() sees to). wide: of a mode that takes 40 MHz or more (DJI V1/V2
// at 50 Mbps, the O3's and O4's widest), which DJI numbers apart from the narrow ones.
struct Marker {
  std::string name;
  double mhz = 0;
  bool wide = false;
  std::optional<Channel> channel;
  bool operator==(const Marker &) const = default;
};

// Where the tab puts a frequency: on the plan's channel, and on the analog channel it would tune. What it is shown as
// is what picking it tunes. kind: what the radio recognised the signal there to be, said before the channel's name
// ("DJI CH3").
struct Spot {
  double mhz = 0;
  std::optional<Marker> marker;
  std::optional<Channel> channel;
  std::optional<SignalKind> kind;
  std::string name() const;
  // On a digital system's channel, or a signal the radio judged digital: not to be watched as analog.
  bool digital() const { return kind || (marker && !channel); }
};

struct Span {
  int lo = 0, hi = 0;  // MHz
  bool operator==(const Span &) const = default;
};
// What the tab shows and sweeps: the low band on its own, every other band and system together.
inline constexpr Span kLowSpan{5340, 5640}, kMainSpan{5635, 5955};
// ExpressLRS at 2.4 GHz, which the radio sweeps for a link (native/dsp/elrs.h): its 80 channels are 2400.4 + n MHz, a
// link hopping over all of them, so none is marked. 3 MHz past the end channels, so that the band is seen to end there.
inline constexpr Span kElrsSpan{2397, 2483};
Span span_of(char band);

// A set of channels to mark over a span: an analog band, or a digital system's.
struct Plan {
  std::string title;
  std::vector<Marker> markers;
  bool analog = false;
  Span span;
  // The marker that a signal at mhz, so wide, is on. Where the plan has channels of a wide mode, a wide signal is on
  // one of those and a narrower one on one of the others: DJI gives one frequency another number in another mode.
  const Marker *near_to(double mhz, double width_mhz) const;
  // That signal: on this plan's channel, else on the analog one it is on (`band`'s first on a tie).
  Spot spot(double mhz, double width_mhz, char band) const;
  Spot spot(const Marker &m) const { return {m.mhz, m, m.channel, std::nullopt}; }
};
// A signal at least this wide (as the radio measures it, 6 dB over the floor) is in one of DJI's wide modes: they take
// 40 or 60 MHz, the narrow ones 10 or 20, analog video 10 to 20.
inline constexpr double kWideMhz = 30;

Plan analog_plan(char band);
const std::vector<std::string> &dji_models();  // the picker's names: "V1/V2", "O3", "O4"
const Plan &dji_plan(int model);
const Plan &elrs_plan();
Plan plan_of(const Settings &s);  // what the tab shows

// ---- HDZero ----
// Its two bands, the only channels its VTX offers, as its goggles pick between them ("HDZero Band") and name them.
enum class HdzBand { Raceband, Lowband };
const char *title(HdzBand b);
const std::vector<Channel> &channels(HdzBand b);  // in the goggles' order: R1-R8, E1, F1, F2, F4; L1-L8
HdzBand hdz_band_of(char band);                   // the one the band the settings are on is in
char hdz_band_picked(HdzBand b, char band);       // the band to be on once b is picked: `band` if that is in it already
const Plan &hdz_plan(HdzBand b);
std::optional<Channel> hdz_channel_at(double mhz, double within);  // HDZero's own, either band's (R7 at 5880, not F8)

// ---- what is on the air ----
const char *label(SignalKind k);                               // "HDZero narrow": before the channel's name
std::optional<SignalKind> signal_kind(std::string_view code);  // the radio's code for it ("hdzero_narrow")

struct OnAir {
  Carrier carrier;
  Spot spot;
};
// Where the tab puts each carrier, left to right; and the Wi-Fi networks to be seen in a span, likewise.
std::vector<OnAir> on_air(const Spectrum &s, const Plan &plan, char band);
std::vector<AirSignal> signals_in(const Spectrum &s, const Span &span, SignalKind kind);
inline std::vector<AirSignal> wifi_in(const Spectrum &s, const Span &span) {
  return signals_in(s, span, SignalKind::Wifi);
}

// ---- tuning ----
// The channel picked is `ch`; on none, the frequency itself (a transmitter off every channel). As HDZero, or not.
void choose(Settings &s, const std::optional<Channel> &ch, double mhz, bool hdzero);
// Something picked on the Spectrum tab, tuned as it is named. HDZero's too: a signal the radio judged HDZero, or one of
// its channels on its plan. False: it is digital and nothing to be watched (anything at all on ELRS's span), and the
// settings stay as they are.
bool pick(Settings &s, const Spot &spot);

}  // namespace kp::desk
