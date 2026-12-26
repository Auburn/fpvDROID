// fpvDROID desktop: the DVR's clips. A clip takes every picture the decoder finishes (PictureKeeper: no copy, and the
// decoder never waits for it), and an encoder of the system's makes an MP4 of them on threads of its own. When clips
// are made is app/dvr_rules.h's to say.
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "app/state.h"
#include "picture_adjust.h"
#include "video.h"

namespace kp::desk {

struct ClipSpec {
  VideoStd std = VideoStd::Ntsc;
  bool wide = false;  // shown at 16:9 (else 4:3): the clip's shape
  bool osd = true;    // HDZero's OSD drawn into it
  int bitrate_bps = 20000000;
  static constexpr int kLeastBps = 500'000, kMostBps = 200'000'000;  // of that: what is beyond them is made at them
  std::string folder;  // it is made there under a name of its own (the time it began), and shows only once it is whole
};

struct ClipFile {
  std::string path;
  int64_t bytes = 0;
  double seconds = 0;     // 0: not known
  int64_t modified = 0;   // s since 1970
};

class Recorder {
public:
  virtual ~Recorder() = default;
  // The encoder this computer's clips are made with, for the DVR tab ("H.264, NVIDIA"); "": none, no recording here.
  // The first call looks for it, which may take a second or two: not on the main thread. (A clip started before does it
  // too.)
  virtual std::string encoder() = 0;
  // Starts a clip. done(ok, words) is called once, from another thread, when it has been saved or has failed; the next
  // clip may be started from it. "" or why it could not start. (The recorder destroyed, a clip being made is saved
  // first.)
  virtual std::string start(const ClipSpec &spec, std::function<void(bool ok, std::string words)> done) = 0;
  virtual void stop() = 0;            // takes no more pictures; done() follows
  virtual bool stopping() = 0;        // it has been told to stop, and is being saved
  virtual bool making() = 0;
  // The decoder's finished pictures (Radio's `keep`): any thread, must not wait.
  virtual void keep(const Frame &f, PictureBuffer &storage) = 0;
  // The picture is another one from here on (another channel, the radio closed): a clip being made ends.
  virtual void feed_ends() = 0;
  // The picture's adjustments (native/render/picture_adjust.h), drawn into the clips as the screen draws them: from the
  // next picture made into the clip's on. Any thread.
  virtual void set_adjust(const PictureAdjust &a) = 0;
};
std::unique_ptr<Recorder> make_recorder();

// The clips fpvDROID has made in `folder`, oldest first. The first look into a folder also gives a clip that was
// under way when the app was ended its name (clear_leftovers()): not on the main thread.
std::vector<ClipFile> clips_in(const std::string &folder);

}  // namespace kp::desk
