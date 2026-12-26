// fpvDROID desktop: the clips as files: their names, where a clip is written until it is whole, and their length.
#pragma once
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <string>
#include <string_view>

#include "recorder.h"

namespace kp::desk {

// Paths are UTF-8 in the app (Windows' own are not).
std::filesystem::path path_of(const std::string &utf8);
std::string utf8_of(const std::filesystem::path &p);

// A clip's file name as the app gives it ("fpvDROID 2026-12-25 14.03.59.mp4", " (2)" before the end where there was
// one). No other file is ever deleted or renamed: one that was renamed, or copied here from a phone, is the user's own.
bool own_clip_name(std::string_view name);

// A clip under way: written as "<its name>.part", which no player opens and clips_in() leaves out, and given its name
// once it is whole. Where neither that nor leave() happened it is deleted with this object.
class PartFile {
public:
  // Makes the folder and the file, empty, named after `began` ("fpvDROID 2026-12-25 14.03.59.mp4", with " (2)" where
  // there is one already). ok() false: it could not be.
  PartFile(const std::string &folder, std::time_t began);
  ~PartFile();
  PartFile(const PartFile &) = delete;
  PartFile &operator=(const PartFile &) = delete;
  bool ok() const { return !_part.empty(); }
  std::string part() const { return utf8_of(_part); }
  std::string name() const { return utf8_of(_whole.filename()); }
  std::string whole() const { return utf8_of(_whole); }
  // The encoder has closed it: mp4_made_whole() of it, waited for a few seconds where another program has the file.
  double made_whole();
  // The clip is whole and closed: its name. Tried for a few seconds. False: it stays as the .part, left there.
  bool publish();
  void leave();  // it stays as it is, for clear_leftovers() to look at another time

private:
  void let_go();
  std::filesystem::path _part, _whole;
  bool _left = false;
};

// The .part files that a clip under way at a crash left in the folder: one with pictures in it is made whole and gets
// its name, one without is deleted once nobody has written to it for ten minutes (another fpvDROID may be at it). Not
// those this process is making. clips_in() does this at its first look into a folder.
void clear_leftovers(const std::string &folder);

// An MP4's length in seconds, from its header (moov, mvhd). 0: it has none, or none that says.
double mp4_seconds(const std::filesystem::path &p);

// A clip written in fragments, which is readable whenever the writing ends (Windows' and ffmpeg's), turned where it lies
// into the ordinary MP4 that every player and editor opens and seeks: the index of all its pictures is added behind
// them, with nothing copied, and a last fragment that is cut short is dropped. Whenever this is ended itself the file
// is readable, and the next call finishes it. An ordinary MP4 is left as it is. The clip's length in seconds; 0: there
// is no picture in it; below 0: that cannot be told now, and the file is as it was: another program has it open to
// write, or for itself alone, or it cannot be read or written.
double mp4_made_whole(const std::filesystem::path &p);

}  // namespace kp::desk
