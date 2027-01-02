// fpvDROID radio: the pilots a scan finds, less a strong transmitter's copy, and the one it watches after.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "band.h"
#include "still.h"

namespace kp {

// What a watch decodes: analog FM video, or HDZero (kepyur's decoder, dsp/hdz).
enum class Kind { Analog, Hdz };
inline const char *kind_name(Kind k) { return k == Kind::Hdz ? "hdzero" : "analog"; }

struct Pilot {
  double mhz = 0;        // analog: measured carrier; HDZero: its channel
  Kind kind = Kind::Analog;
  std::string name;      // nearest standard channel ("R4"), "" if none
  std::string std_name;  // NTSC / PAL; HDZero: "HDZero"
  float snr_db = 0;      // analog: its hump over the floor; HDZero: its band over the floor (the scan's spectrum)
  float lock = 0;        // analog: the sync check's locked fraction
  float evm_db = 0;      // HDZero: the decoder's constellation error at the scan's lock test (more negative: cleaner)
  hdz::Band band = hdz::Band::Wide;  // HDZero: its band (the narrow is 540p60's: dsp/hdz/band.h)
  int64_t seen_ms = 0;   // steady-clock ms of its last sighting (the status's age_s)
  std::shared_ptr<const Still> still;  // what it sends (null: no picture of it was whole yet) ...
  uint64_t still_id = 0;  // ... and that still's number, once listed (Pilots::still; 0: none)
  int unseen = 0;         // the passes begun since its last sighting, in a scan that repeats (0: seen in this one)
};

// A pilot to watch: where, and as what.
struct WatchPick {
  double mhz = 0;  // 0: nothing
  Kind kind = Kind::Analog;
};

// A pilot taken as the copy of another (Pilots::add), for the log.
struct PilotCopy {
  double mhz, of_mhz;
};

// The pilots of the scan under way, or of the last one (list(): strongest first). Every frequency here is in MHz.
//
// add() takes each step's pilots. One within kSameMhz of a listed pilot of its kind is that pilot seen again (the steps
// overlap):
// it takes the listed one's place unless it is more than kWeakerDb weaker. Then a pilot within kCopyMhz of one at least
// kCopyDb stronger is taken as that one's copy (a strong analog VTX shows one beside itself: README) and leaves the
// list. They are weighed strongest first, each against the pilots kept before it that are not copies, so a copy hides
// nothing, and one seen before its VTX is listed until the VTX is seen: whoever shows the list must take it as it is
// each time, and not add up what it has held. The pilot within kSameMhz of keep_mhz (the
// channel the user is on, or chose; 0: none) is never taken as a copy: whether it is one cannot be told for sure, and
// a scan does not move the user to another VTX. Kept so beside its VTX, it hides nothing either. Copies are an analog
// VTX's: an HDZero pilot is never taken as one, nor makes one of an analog pilot beside it.
//
// A scan that repeats keeps its list from pass to pass (next_pass): a pilot's first sighting in a pass takes its place
// however weak (the VTX has moved), and one that kMissedPasses have gone by without leaves the list. Its still is the
// last sighting's that had one.
//
// Not thread-safe: the Radio keeps it under its lock.
class Pilots {
public:
  // Sightings this close are one VTX: two VTXs 4 MHz apart could not both give a picture.
  static constexpr double kSameMhz = 4;
  // A later sighting this much weaker is a worse view of the pilot (it sits elsewhere in the step), not news.
  static constexpr float kWeakerDb = 3;
  // FPVDesktopWiFiReceiver's: the copy it measured was 12 MHz from its VTX.
  static constexpr double kCopyMhz = 15;
  // FPVDesktopWiFiReceiver's, a dB under its copy's 3: a hump's peak moves by about half a dB from scan to scan.
  static constexpr float kCopyDb = 2;
  // A VTX may be missed by a pass (it faded, or the stream lost blocks just there) without being gone.
  static constexpr int kMissedPasses = 3;

  // A scan starts: what the last one found goes.
  void begin_scan() { _list.clear(); }
  // The scan goes round again.
  void next_pass();
  // A step's pilots into the list (merge), then the copies out of it (drop_copies). Returns those copies.
  std::vector<PilotCopy> add(const std::vector<Pilot> &found, double keep_mhz);
  // What to watch once the scan has ended: the listed pilot of resume_kind within kSameMhz of resume_mhz (the channel
  // watched before, or asked for; 0: none), else one of the other kind there (the VTX on that channel was changed),
  // the last in the list if several are; else the strongest listed; else resume_mhz as resume_kind all the same.
  // mhz 0: nothing to watch.
  WatchPick watch_after_scan(double resume_mhz, Kind resume_kind = Kind::Analog) const;
  const std::vector<Pilot> &list() const { return _list; }
  // The listed still of that number (no two ever have the same). Null: not listed any more.
  std::shared_ptr<const Still> still(uint64_t id) const;

private:
  void merge(const std::vector<Pilot> &found);
  std::vector<PilotCopy> drop_copies(double keep_mhz);

  std::vector<Pilot> _list;
  uint64_t _stills = 0;  // the last still's number
};

}  // namespace kp
