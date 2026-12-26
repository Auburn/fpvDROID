// fpvDROID desktop: the Engine of the app: native/radio's Radio, whose pictures go to the Screen and the Recorder. What
// the Android app has in native/jni/fpvdroid_jni.cpp, with that file's rules: a clip ends before a call that sends the
// picture elsewhere, and the screen is cleared after it.
#pragma once
#include <memory>
#include <string>

#include "app/engine.h"
#include "display/screen.h"
#include "record/recorder.h"

namespace kp::desk {

class NativeEngine final : public Engine {
public:
  NativeEngine(Screen &screen, Recorder &recorder);  // both outlive it
  ~NativeEngine() override;

  std::string usb3_switch(const Adapter &a) override;
  std::string open(const Adapter &a) override;
  void close() override;
  bool superspeed() override;
  void scan(double prefer_hz, bool hdzero) override;
  void watch(double hz, bool fresh, bool hdzero) override;
  void idle() override;
  void sweep(double lo_hz, double hi_hz) override;
  Spectrum spectrum(double lo_hz, double hi_hz) override;
  void stream_test(int rate_sel, double seconds) override;
  bool set_signal(const Settings &s) override;
  void set_picture(const Settings &s) override;
  void set_view(const Settings &s) override;
  void set_card_label(const std::string &label) override;
  void hold_picture(int ms) override;
  int64_t picture_generation() override;
  RadioStatus status() override;
  PictureDelay latency() override;
  void record_iq(double seconds, const std::string &prefix, Recording::File into) override;
  Recording::Progress recording() override;
  void log(const std::string &line) override;

private:
  struct Impl;
  std::unique_ptr<Impl> _i;
};

}  // namespace kp::desk
