// fpvDROID desktop: what the app's rules ask of the radio, the screen and the recorder: the Android app's Engine
// (Native.kt), in C++. The app's is NativeEngine (engine_native, over native/radio's Radio and display/screen.h); a test
// puts a stand-in in its place. Every call comes from the session's own thread, but for open(), close() and usb3_switch(),
// which block for seconds and come from the link's worker, one at a time.
#pragma once
#include <cstdint>
#include <optional>
#include <string>

#include "radio_status.h"
#include "radio/recording.h"  // (native: how an IQ capture stands, and the file it goes into)
#include "settings.h"
#include "state.h"

namespace kp::desk {

// An adapter as the bus lists it.
struct Adapter {
  int bus = 0;
  std::string port;  // "1.4"
  int vid = 0, pid = 0;
  int speed = 0;     // libusb's: 3 high speed (USB 2), 4 and more SuperSpeed (USB 3)
  enum class Access { Ok, WrongDriver, Denied, Busy } access = Access::Ok;
  std::string driver;  // the driver bound to it, where the system says ("rtwlanu", "rtw88_8822bu"; "": not known)
  std::string key() const { return std::to_string(bus) + ":" + port; }
  bool operator==(const Adapter &) const = default;
};

class Engine {
public:
  virtual ~Engine() = default;
  // ---- the adapter ----
  virtual std::string usb3_switch(const Adapter &a) = 0;  // "requested": it leaves the bus and comes back at USB 3
  virtual std::string open(const Adapter &a) = 0;         // seconds; "" or what went wrong
  virtual void close() = 0;
  virtual bool superspeed() = 0;
  // ---- the radio ----
  virtual void scan(double prefer_hz, bool hdzero) = 0;
  virtual void watch(double hz, bool fresh, bool hdzero) = 0;  // fresh: another channel, the old picture goes at once
  virtual void idle() = 0;
  virtual void sweep(double lo_hz, double hi_hz) = 0;
  virtual Spectrum spectrum(double lo_hz, double hi_hz) = 0;
  virtual void stream_test(int rate_sel, double seconds) = 0;
  // True: something changed that a watch takes only when it starts (rate, gain, off-centre tuning)
  virtual bool set_signal(const Settings &s) = 0;
  virtual void set_picture(const Settings &s) = 0;  // the decoder's switches, the OSD, Hide, Vsync
  virtual void set_view(const Settings &s) = 0;
  virtual void set_card_label(const std::string &label) = 0;
  virtual void hold_picture(int ms) = 0;
  virtual int64_t picture_generation() = 0;
  virtual RadioStatus status() = 0;
  virtual PictureDelay latency() = 0;
  // ---- IQ captures ----
  // The next `seconds` of the watched channel into that file, and PREFIX.json and PREFIX.seq beside it (Radio::record).
  // 0 s: the one that waits is taken back.
  virtual void record_iq(double seconds, const std::string &prefix, Recording::File into) = 0;
  virtual Recording::Progress recording() = 0;
  virtual void log(const std::string &line) = 0;
};

}  // namespace kp::desk
