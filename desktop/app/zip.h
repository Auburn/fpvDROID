// fpvDROID desktop: the .zip of an IQ capture (dev_tools.h). Its first file is the samples, which the radio writes straight
// into it (Radio::record), so that gigabytes are written once: the Android app's CaptureZip.kt. All of it is stored as it
// is: the radio has packed the samples already, and the rest is a few MB.
#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "files.h"
#include "radio/recording.h"  // (native)

namespace kp::desk {

class Zip {
public:
  // A zip at `path` begun, as WholeFile::part_of(path), and open where the bytes of its first file go, for somebody else to
  // write them. Null: it cannot be (errno).
  static Recording::File begin(const std::string &path, const std::string &first);
  // ... and gone on with once they are there, `size` of them with that CRC-32. (What was written behind them goes.)
  Zip(const std::string &path, const std::string &first, int64_t size, uint32_t crc);

  bool made() const { return _out.made(); }  // false: it cannot be gone on with
  bool add(const std::string &name, std::string_view bytes);
  bool finish();  // that was all of it: it gets its name
  int64_t size() const { return _out.size(); }
  const std::string &error() const { return _out.error(); }

private:
  struct Entry {
    std::string name;
    uint32_t size, crc, at;  // its bytes; where in the zip its header is
  };
  static std::string header(const Entry &e, uint32_t when);
  bool room_for(int64_t n);

  WholeFile _out;
  std::vector<Entry> _entries;
  const uint32_t _when;  // for all of them: now, as DOS wrote a date and a time
};

}  // namespace kp::desk
