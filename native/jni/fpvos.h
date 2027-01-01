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
#include "hdz/osd_draw.h"
#include "screen.h"
#include "solo.h"
#include "stream.h"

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
  void move(int mhz) { _solo.move_to(mhz); }
  void set_auto_hop() { _solo.set_auto_hop(); }
  // The air unit's share of the link for the picture: 0, 2; -1: as it is.
  void set_share(int share);
  void set_link(int profile, int max_mcs, int strips) { _solo.set_link(profile, max_mcs, strips); }
  void set_air_setting(int id, int32_t value) { _solo.set_air_setting(id, value); }
  void set_mode(const std::string &mode) { _solo.set_mode(mode); }
  void bind() { _solo.bind(); }
  void set_narrow(int mhz) { _solo.set_narrow(mhz); }
  void set_width(int mhz) { _solo.set_width(mhz); }  // the link's: 5, 10 or 20; taken up at the next start()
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
  // A decoder and the buffers it writes into: one for whole pictures, one for each strip where they come in strips.
  struct Part {
    Fpvos *self = nullptr;
    int k = 0;
    AImageReader *reader = nullptr;
    AMediaCodec *codec = nullptr;
    std::vector<uint8_t> sps;    // the parameter set the decoder has
    int pending = 0;             // pictures in the decoder, about
    std::deque<AImage *> made;   // decoded, waiting for the other strips of their picture (under _im)
  };
  bool open_reader(int k);
  bool open_decoder(int k);
  void close_decoder(int k);
  void drain(int k, int64_t wait_us);
  static void image_ready(void *part, AImageReader *reader);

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
  Part _part[ar8030::kStripsMost];
  std::mutex _im;
  std::atomic<int> _strips{1}, _overlap{0};  // of the pictures now coming (strips 0: not known yet)
  std::atomic<unsigned> _n_out{0};  // pictures posted since the last log line
  std::atomic<uint64_t> _shown{0};
  std::atomic<int64_t> _shown_at{0};  // ms
  double _fps = 0;
  uint64_t _fps_from = 0;
  int64_t _fps_at = 0;

  std::mutex _om;
  ar8030::Osd _osd;
  OsdLayer _osd_layer;
  hdz::Osd _drawn{};   // the OSD last drawn, and when
  int64_t _drawn_at = 0;
  int64_t _air_at = 0;
  bool _stopped = false;  // the picture, after there had been one
  int64_t _stopped_at = 0;
};

}  // namespace kp
