// fpvDROID: an fpvOS air unit received by the adapter alone (native/fpvos/solo.h), its H.265 video on the phone's own
// decoder, and its pictures handed to the screen as they come out of it: no pixel goes through the CPU.
#pragma once
#include <media/NdkImageReader.h>
#include <media/NdkMediaCodec.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "osd.h"
#include "osd_draw.h"
#include "screen.h"
#include "solo.h"

namespace kp {

class Fpvos {
public:
  Fpvos(Screen &screen, const OsdPainter &font) : _screen(screen), _font(font) {}
  ~Fpvos() { stop(); }

  // fd: the adapter, closed by the app's own radio first. dir: the replies and layouts (with the trailing slash).
  void start(int fd, const std::string &dir);
  void stop();
  bool running() const { return _running; }
  // mhz: the air unit's channel (0: look for it). power, standby: as app::Solo::set_air. Any time.
  void set(int mhz, int power, int standby);
  // The air unit's share of the link for the picture: 0, 2; -1: as it is.
  void set_share(int share);
  void bind() { _solo.bind(); }
  void set_wide(bool wide) { _solo.set_wide(wide); }  // a 10 MHz link; taken up at the next start()
  void set_osd_shown(bool on) { _osd_shown = on; }
  std::string status_json();

private:
  struct Picture {
    std::vector<uint8_t> data;
    bool key = false;
  };
  void take(const uint8_t *d, size_t n, bool key);
  void telemetry(const uint8_t *d, size_t n);
  void decode_loop();
  bool open_decoder();
  void close_decoder();
  static void image_ready(void *self, AImageReader *reader);

  std::atomic<int> _width{1920}, _height{1080};  // of the video, as the decoder says
  Screen &_screen;
  const OsdPainter &_font;
  app::Solo _solo;
  std::atomic<bool> _running{false}, _quit{false}, _osd_shown{true};
  std::chrono::steady_clock::time_point _started;
  uint64_t _polls = 0;  // (banks, while there are none to count)

  std::mutex _m;
  std::condition_variable _cv;
  std::deque<Picture> _queue;
  std::vector<uint8_t> _start;  // the last keyframe (the decoding thread's)
  std::string _error;    // the decoder's

  std::thread _thread;
  AImageReader *_reader = nullptr;
  AMediaCodec *_codec = nullptr;
  std::atomic<uint64_t> _shown{0};
  std::atomic<int64_t> _shown_at{0};  // ms
  double _fps = 0;
  uint64_t _fps_from = 0;
  int64_t _fps_at = 0;

  std::mutex _om;
  ar8030::Osd _osd;
  std::vector<uint8_t> _overlay;
  hdz::Osd _drawn{};   // the OSD last drawn, and when
  int64_t _drawn_at = 0;
  int64_t _air_at = 0;
  bool _stopped = false;  // the picture, after there had been one
  int64_t _stopped_at = 0;
};

}  // namespace kp
