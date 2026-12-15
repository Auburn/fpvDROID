// fpvDROID JNI: the Kotlin app's view of the radio and the screen (com.fpvdroid.app.Native).
#include <android/native_window_jni.h>
#include <jni.h>
#include <unistd.h>
#ifdef FPVDROID_LIBUSB_RUNTIME_TEST
#include <dlfcn.h>
#include <libusb.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "log.h"
#include "optical_line_capture.h"
#include "optical_measurement.h"
#include "radio.h"
#include "screen.h"
#include "test_card.h"
#include "usbmode.h"
#include "video.h"
#include "video_renderer.h"

using namespace kp;

namespace {

// ---- log file ----
std::mutex g_log_m;
FILE *g_log = nullptr;
void file_sink(LogLevel l, const char *line) {
  std::lock_guard<std::mutex> lk(g_log_m);
  if (!g_log) return;
  timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  tm t;
  localtime_r(&ts.tv_sec, &t);
  static const char tag[] = {'D', 'I', 'W', 'E'};
  std::fprintf(g_log, "%02d:%02d:%02d.%03ld %c %s\n", t.tm_hour, t.tm_min, t.tm_sec, ts.tv_nsec / 1000000,
               tag[static_cast<int>(l)], line);
  std::fflush(g_log);
}

std::unique_ptr<Screen> g_screen;
std::unique_ptr<Radio> g_radio;
OpticalLineCapture g_optical_lines;
std::mutex g_optical_measurement_mutex;
std::unique_ptr<OpticalMeasurement> g_optical_measurement;
bool g_optical_measurement_active = false;
std::atomic<bool> g_optical_new_session{false};
int g_optical_roi_row_begin = -1, g_optical_roi_row_end = -1;
int g_optical_roi_bin_begin = -1, g_optical_roi_bin_end = -1;
uint64_t g_optical_measurement_drop_baseline = 0;
OpticalMeasurementStats g_optical_stats_baseline{};
// Serializes JNI-side queue consumers and clear operations; decoder push remains the sole producer.
std::mutex g_optical_line_poll_mutex;
struct OpticalFrameCommit {
  int64_t presentation_time_ns = 0;  // sampled from native steady_clock in the Android frame-commit callback
  int64_t frame_time_ns = 0;   // Choreographer's vsync/frame timeline timestamp
  bool white = false;
  bool present_fence = false;
};
constexpr size_t kOpticalFrameCommitCapacity = 128;
std::array<OpticalFrameCommit, kOpticalFrameCommitCapacity> g_optical_frame_commits{};
size_t g_optical_frame_commit_head = 0, g_optical_frame_commit_tail = 0, g_optical_frame_commit_count = 0;
uint64_t g_optical_frame_commit_drops = 0;
std::mutex g_optical_frame_commit_mutex;
bool g_optical_capture_on = false;
// Keeps an open and a close from overlapping. Only the worker that opens and closes takes it: the mode calls (scan,
// watch, idle, streamTest) come from the main thread, which must never wait out a radio bring-up, and they need
// no more than the radio's own lock (each only sets the mode, the radio ignores them while it is not open, and
// an open or close sets the mode itself when it is done).
std::mutex g_api;

// ---- test picture ----
// The screen side of the app without an adapter (the "testcard" extra): the test card as if it were decoded
// video, 30 times a second, with its bar moving.
std::mutex g_card_m;
std::thread g_card;
std::atomic<bool> g_card_on{false};

void card_stop() {
  std::lock_guard<std::mutex> l(g_card_m);
  g_card_on = false;
  if (g_card.joinable()) g_card.join();
}

void card_start() {
  card_stop();
  std::lock_guard<std::mutex> l(g_card_m);
  g_card_on = true;
  g_card = std::thread([] {
    std::vector<uint8_t> px;
    const int w = DecoderOpts{}.width, h = kNtsc.window.frame_lines();  // the size of an NTSC frame from the decoder
    for (int tick = 1; g_card_on; tick++) {
      test_card(px, w, h, tick);
      if (g_screen) g_screen->post(Frame{px.data(), w, h, 0, h});
      std::this_thread::sleep_for(std::chrono::milliseconds(33));
    }
  });
}

// ---- debug switches for wifi-sdr / devourer (the "env" extra: WSDR_URB_DEPTH and the like) ----
// They read theirs from the environment, on the radio's threads, and setenv is not safe beside a getenv on another
// thread. So the ones asked for wait here, and go into the environment in Native_open with the radio closed.
std::mutex g_env_m;
std::vector<std::pair<std::string, std::string>> g_env_wanted;  // name, value ("" removes it)

void apply_env() {
  std::lock_guard<std::mutex> l(g_env_m);
  for (const auto &[k, v] : g_env_wanted) {
    if (v.empty()) unsetenv(k.c_str());
    else setenv(k.c_str(), v.c_str(), 1);
  }
  g_env_wanted.clear();
}

std::string jstring_of(JNIEnv *env, jstring s) {
  const char *p = env->GetStringUTFChars(s, nullptr);
  std::string out = p ? p : "";
  if (p) env->ReleaseStringUTFChars(s, p);
  return out;
}

// wifi-sdr reports what its stream does (a start that had to be repeated, a bank dropped, where the chip's CPU got
// to) on stderr, which Android sends nowhere. Into the log with it, a line at a time.
void forward_stderr() {
  int p[2];
  if (pipe(p) != 0) return;
  if (dup2(p[1], STDERR_FILENO) < 0) {
    close(p[0]);
    close(p[1]);
    return;
  }
  close(p[1]);
  setvbuf(stderr, nullptr, _IOLBF, 0);
  std::thread([fd = p[0]] {
    std::string line;
    char buf[512];
    for (;;) {
      const ssize_t n = read(fd, buf, sizeof buf);
      if (n <= 0) return;
      for (ssize_t i = 0; i < n; i++) {
        if (buf[i] != '\n') {
          line += buf[i];
          continue;
        }
        if (!line.empty()) KP_LOGW("wsdr: %s", line.c_str());
        line.clear();
      }
    }
  }).detach();
}
}  // namespace

// Native is a Kotlin object: these are its instance methods, and the second argument is that one instance
// (unused), whatever its type is spelled as.
extern "C" {

// Every new activity calls this on its main thread, possibly while an earlier one's radio is still being opened
// (seconds, or for ever if the adapter hangs): so not under g_api, and the screen and radio are made only once.
JNIEXPORT void JNICALL Java_com_fpvdroid_app_Native_init(JNIEnv *env, jclass, jstring log_path) {
  const std::string p = jstring_of(env, log_path);
  {
    std::lock_guard<std::mutex> lk(g_log_m);
    if (!g_log) g_log = std::fopen(p.c_str(), "a");
  }
  set_log_sink(file_sink);
  static std::once_flag made;
  std::call_once(made, [] {
    forward_stderr();
    g_screen = std::make_unique<Screen>();
    g_radio = std::make_unique<Radio>([](const Frame &f) { g_screen->post(f); },
        [](const CompletedLine &line) { g_optical_lines.push(line); });
  });
  KP_LOGI("fpvDROID native ready");
}

#ifdef FPVDROID_LIBUSB_RUNTIME_TEST
// CI-only diagnostic: verify that the separately packaged libusb was substituted at runtime,
// then exercise its public initialization API without requiring a physical USB adapter.
JNIEXPORT jint JNICALL Java_com_fpvdroid_app_NativeLibusbProbe_probe(JNIEnv *, jclass) {
  void *handle = dlopen("libusb-1.0.so", RTLD_NOW | RTLD_LOCAL);
  if (!handle) return -1000;
  using Marker = int (*)();
  auto marker = reinterpret_cast<Marker>(dlsym(handle, "fpvdroid_libusb_runtime_test_marker"));
  if (!marker || marker() != 0x4c555342) {
    dlclose(handle);
    return -1001;  // the APK still contains the original library, not the modified replacement
  }
  const libusb_version *version = libusb_get_version();
  if (!version || version->major != 1 || version->minor != 0 || version->micro != 29) {
    dlclose(handle);
    return -1002;
  }
  // Android may not grant global USB device discovery to an ordinary app. This option is
  // specifically intended for Android and validates libusb context initialization without
  // requiring a physical USB device or privileged access to /dev/bus/usb.
  libusb_init_option option{};
  option.option = LIBUSB_OPTION_NO_DEVICE_DISCOVERY;
  libusb_context *context = nullptr;
  const int result = libusb_init_context(&context, &option, 1);
  if (result == 0 && context) libusb_exit(context);
  dlclose(handle);
  return result;
}

#endif  // FPVDROID_LIBUSB_RUNTIME_TEST

JNIEXPORT jstring JNICALL Java_com_fpvdroid_app_Native_usb3Switch(JNIEnv *env, jclass, jint fd) {
  std::string detail;
  const auto r = wsdr::request_usb3_fd(fd, &detail);
  std::string out = wsdr::usb3_switch_name(r);
  if (!detail.empty()) out += ": " + detail;
  KP_LOGI("usb3 switch: %s", out.c_str());
  return env->NewStringUTF(out.c_str());
}

JNIEXPORT jstring JNICALL Java_com_fpvdroid_app_Native_open(JNIEnv *env, jclass, jint fd) {
  std::lock_guard<std::mutex> l(g_api);
  try {
    g_radio->close();  // open() would; before the environment changes, so that none of its threads is reading it
    apply_env();
    g_radio->open(fd);
    return env->NewStringUTF("");
  } catch (const std::exception &e) {
    KP_LOGE("open failed: %s", e.what());
    return env->NewStringUTF(e.what()[0] ? e.what() : "open failed");
  }
}

JNIEXPORT void JNICALL Java_com_fpvdroid_app_Native_close(JNIEnv *, jclass) {
  std::lock_guard<std::mutex> l(g_api);
  if (g_radio) g_radio->set_line_capture_enabled(false);
  g_optical_lines.set_enabled(false);
  if (g_radio) g_radio->close();
  {
    std::lock_guard<std::mutex> poll_lock(g_optical_line_poll_mutex);
    g_optical_lines.clear();
  }
  if (g_screen) g_screen->clear();
  {
    std::lock_guard<std::mutex> measurement_lock(g_optical_measurement_mutex);
    if (g_optical_measurement) g_optical_measurement->abort_run();
    g_optical_measurement.reset();
    g_optical_measurement_active = false;
  }
}

JNIEXPORT jboolean JNICALL Java_com_fpvdroid_app_Native_superspeed(JNIEnv *, jclass) {
  return g_radio && g_radio->superspeed();
}

// hdzero: what a frequency is watched as (HDZero, else analog)
JNIEXPORT void JNICALL Java_com_fpvdroid_app_Native_scan(JNIEnv *, jclass, jdouble prefer_hz, jboolean hdzero) {
  if (g_radio) g_radio->scan(prefer_hz, hdzero ? Kind::Hdz : Kind::Analog);
  if (g_screen) g_screen->clear();
}

// fresh: another channel (the old picture goes at once), not the same one again after a settings change
JNIEXPORT void JNICALL Java_com_fpvdroid_app_Native_watch(JNIEnv *, jclass, jdouble hz, jboolean fresh,
                                                          jboolean hdzero) {
  if (g_radio) g_radio->watch(hz, hdzero ? Kind::Hdz : Kind::Analog);
  if (fresh && g_screen) g_screen->clear();
}

JNIEXPORT void JNICALL Java_com_fpvdroid_app_Native_idle(JNIEnv *, jclass) {
  if (g_radio) g_radio->idle();
}

// The Spectrum tab: no picture while it sweeps, so the preview shows the channel's card (as in a scan), not a
// frame that looks live.
JNIEXPORT void JNICALL Java_com_fpvdroid_app_Native_sweep(JNIEnv *, jclass, jdouble lo_hz, jdouble hi_hz) {
  if (g_radio) g_radio->sweep(lo_hz, hi_hz);
  if (g_screen) g_screen->clear();
}

JNIEXPORT jstring JNICALL Java_com_fpvdroid_app_Native_spectrum(JNIEnv *env, jclass, jdouble lo_hz, jdouble hi_hz) {
  const std::string s = g_radio ? g_radio->spectrum_json(lo_hz, hi_hz) : std::string("{}");
  return env->NewStringUTF(s.c_str());
}

JNIEXPORT void JNICALL Java_com_fpvdroid_app_Native_streamTest(JNIEnv *, jclass, jint rate_sel, jdouble seconds) {
  if (g_radio) g_radio->stream_test(rate_sel, seconds);
}

// The setters that return a jboolean: true when the radio says a watch must be started again to have the change.
JNIEXPORT jboolean JNICALL Java_com_fpvdroid_app_Native_setWatchRate(JNIEnv *, jclass, jint rate_sel) {
  return g_radio && g_radio->set_watch_rate(rate_sel);
}

JNIEXPORT jboolean JNICALL Java_com_fpvdroid_app_Native_setGain(JNIEnv *, jclass, jdouble db) {
  return g_radio && g_radio->set_gain(db);
}

// mode: 0 = Off (A), 1 = Combine, 2 = Best, 3 = Fusion (independent same-frequency A/B decoders).
JNIEXPORT void JNICALL Java_com_fpvdroid_app_Native_setDiversity(JNIEnv *, jclass, jint mode) {
  if (g_radio)
    g_radio->set_diversity(mode == 1 ? Diversity::Combine :
                           mode == 2 ? Diversity::Best :
                           mode == 3 ? Diversity::Fusion : Diversity::Off);
}

JNIEXPORT void JNICALL Java_com_fpvdroid_app_Native_setBlindSpotRepair(JNIEnv *, jclass, jboolean on) {
  if (g_radio) g_radio->set_blind_spot_repair(on);
}

JNIEXPORT jboolean JNICALL Java_com_fpvdroid_app_Native_setOffsetTuning(JNIEnv *, jclass, jboolean on) {
  return g_radio && g_radio->set_offset_tuning(on);
}

JNIEXPORT void JNICALL Java_com_fpvdroid_app_Native_setPicture(JNIEnv *, jclass, jboolean comb, jboolean smooth,
                                                             jboolean strips) {
  PictureOpts p;
  p.comb = comb;
  p.smooth_lines = smooth;
  p.strips = strips;
  if (g_radio) g_radio->set_picture(p);
  if (g_screen) g_screen->set_strips(p.strips);
}

// The picture's delay on screen (render/latency.h), over the last second, as JSON.
JNIEXPORT jstring JNICALL Java_com_fpvdroid_app_Native_latency(JNIEnv *env, jclass) {
  const std::string s = g_screen ? g_screen->latency_json() : std::string("{}");
  return env->NewStringUTF(s.c_str());
}

JNIEXPORT void JNICALL Java_com_fpvdroid_app_Native_setView(JNIEnv *, jclass, jfloat aspect, jint fit, jfloat scale,
                                                          jboolean stereo, jfloat eye_shift, jfloat offset_x,
                                                          jfloat offset_y) {
  if (!g_screen) return;
  ViewOpts v;
  v.aspect = aspect > 0 ? aspect : 4.f / 3;
  v.fit = fit == 1 ? Fit::Stretch : fit == 2 ? Fit::Crop : Fit::Fit;
  v.scale = std::clamp(scale, 0.2f, 3.f);
  v.stereo = stereo;
  v.eye_shift = std::clamp(eye_shift, -0.25f, 0.25f);
  v.offset_x = std::clamp(offset_x, -0.5f, 0.5f);
  v.offset_y = std::clamp(offset_y, -0.5f, 0.5f);
  g_screen->set_view(v);
}

JNIEXPORT void JNICALL Java_com_fpvdroid_app_Native_setBackdrop(JNIEnv *, jclass, jboolean on, jboolean now) {
  if (g_screen) g_screen->set_backdrop(on, now);
}

JNIEXPORT void JNICALL Java_com_fpvdroid_app_Native_setCardLabel(JNIEnv *env, jclass, jstring label) {
  if (g_screen) g_screen->set_card_label(jstring_of(env, label));
}

JNIEXPORT void JNICALL Java_com_fpvdroid_app_Native_setPreview(JNIEnv *, jclass, jint left, jint top, jint right,
                                                             jint bottom, jfloat radius) {
  if (!g_screen) return;
  const float w = static_cast<float>(std::max(0, right - left)), h = static_cast<float>(std::max(0, bottom - top));
  g_screen->set_preview(Preview{Rect{static_cast<float>(left), static_cast<float>(top), w, h}, std::max(0.f, radius)});
}

JNIEXPORT void JNICALL Java_com_fpvdroid_app_Native_record(JNIEnv *env, jclass, jdouble seconds, jstring prefix) {
  const std::string p = jstring_of(env, prefix);
  if (g_radio) g_radio->record(seconds, p);
}

// HDZero's OSD font (the goggles' BTFL_000.bmp, as Bitmap.getPixels gives it: 0xAARRGGBB, w x h), drawn into its pictures
// (radio/osd_draw.h). False: no radio, or too small a font.
JNIEXPORT jboolean JNICALL Java_com_fpvdroid_app_Native_setOsdFont(JNIEnv *env, jclass, jintArray argb, jint w, jint h) {
  if (!g_radio || !argb || env->GetArrayLength(argb) < jsize(w) * h) return false;
  std::vector<uint32_t> px(size_t(w) * h);
  env->GetIntArrayRegion(argb, 0, jsize(px.size()), reinterpret_cast<jint *>(px.data()));
  return g_radio->set_osd_font(px.data(), w, h);
}

JNIEXPORT void JNICALL Java_com_fpvdroid_app_Native_setOsd(JNIEnv *, jclass, jboolean on) {
  if (g_radio) g_radio->set_osd_shown(on);
}

JNIEXPORT void JNICALL Java_com_fpvdroid_app_Native_setHdzHide(JNIEnv *, jclass, jboolean on) {
  if (g_radio) g_radio->set_hdz_hide(on);
}

JNIEXPORT jstring JNICALL Java_com_fpvdroid_app_Native_status(JNIEnv *env, jclass) {
  std::string s = g_radio ? g_radio->status_json() : std::string("{\"open\":false}");
  if (g_screen && !s.empty() && s.back() == '}') {
    s.pop_back();
    s += ",\"render\":" + g_screen->render_json() + "}";
  }
  return env->NewStringUTF(s.c_str());
}

JNIEXPORT void JNICALL Java_com_fpvdroid_app_Native_setOpticalCapture(JNIEnv *, jclass, jboolean enabled) {
  std::lock_guard<std::mutex> poll_lock(g_optical_line_poll_mutex);
  if (g_radio) g_radio->set_line_capture_enabled(enabled);
  if (enabled) {
    g_optical_new_session.store(true, std::memory_order_release);
    OpticalLineSample discard;
    while (g_optical_lines.pop(discard)) {}
    {
      std::lock_guard<std::mutex> lock(g_optical_frame_commit_mutex);
      g_optical_capture_on = true;
      g_optical_frame_commit_head = g_optical_frame_commit_tail = g_optical_frame_commit_count = 0;
      g_optical_frame_commit_drops = 0;
    }
    g_optical_lines.set_enabled(true);
  } else {
    {
      std::lock_guard<std::mutex> lock(g_optical_frame_commit_mutex);
      g_optical_capture_on = false;
    }
    g_optical_lines.set_enabled(false);
  }
}

// Android supplies either a SurfaceFlinger present-fence signal or the HWUI commit proxy.
// Both are monotonic timestamps in the decoder's CLOCK_MONOTONIC domain, but are never mixed
// within one measurement because their systematic offsets are not interchangeable.
JNIEXPORT void JNICALL Java_com_fpvdroid_app_Native_recordOpticalFrameCommit(
    JNIEnv *, jclass, jboolean white, jlong frame_time_ns, jlong presentation_time_ns,
    jboolean present_fence) {
  if (frame_time_ns <= 0 || presentation_time_ns <= 0) return;
  const bool is_present_fence = present_fence == JNI_TRUE;
  {
    std::lock_guard<std::mutex> measurement_lock(g_optical_measurement_mutex);
    if (g_optical_measurement_active && g_optical_measurement) {
      const double presented_s = static_cast<double>(presentation_time_ns) * 1e-9;
      if (!g_optical_measurement->record_presented(presented_s, white == JNI_TRUE, is_present_fence))
        KP_LOGW("optical: rejected presented transition (timestamp/order/source mismatch)");
    }
  }
  std::lock_guard<std::mutex> lock(g_optical_frame_commit_mutex);
  if (!g_optical_capture_on) return;
  if (g_optical_frame_commit_count == kOpticalFrameCommitCapacity) {
    ++g_optical_frame_commit_drops;
    return;
  }
  g_optical_frame_commits[g_optical_frame_commit_tail] = {
      static_cast<int64_t>(presentation_time_ns), static_cast<int64_t>(frame_time_ns),
      white == JNI_TRUE, is_present_fence};
  g_optical_frame_commit_tail = (g_optical_frame_commit_tail + 1) % kOpticalFrameCommitCapacity;
  ++g_optical_frame_commit_count;
}

// Drain at most max_rows compact decoded-line observations. The decode callback never enters JNI;
// JSON formatting and allocation happen only on this caller/polling thread.
JNIEXPORT jstring JNICALL Java_com_fpvdroid_app_Native_opticalLines(JNIEnv *env, jclass, jint max_rows) {
  const size_t limit = static_cast<size_t>(std::clamp(max_rows, 1, 4096));
  // Pop under a short lock so setOpticalCapture's initial drain and Native.close's clear
  // cannot become a second consumer or race the SPSC queue indices. Serialize after unlocking.
  std::vector<OpticalLineSample> samples;
  samples.reserve(limit);
  // Serialize queue draining with start/finish/abort so a batch cannot be assigned to
  // the next run after a user stops the current one.
  std::unique_lock<std::mutex> measurement_lock(g_optical_measurement_mutex);
  {
    std::lock_guard<std::mutex> poll_lock(g_optical_line_poll_mutex);
    OpticalLineSample sample;
    while (samples.size() < limit && g_optical_lines.pop(sample)) {
      if (g_optical_measurement_active && g_optical_measurement)
        g_optical_measurement->push_line(sample);
      samples.push_back(sample);
    }
  }
  // JSON formatting is outside the measurement lock so UI-thread presentation callbacks
  // never wait for a large telemetry batch to be serialized.
  measurement_lock.unlock();

  std::string out = "{\"dropped\":" + std::to_string(g_optical_lines.dropped()) + ",\"rows\":[";
  for (size_t index = 0; index < samples.size(); ++index) {
    if (index) out += ",";
    const auto &sample = samples[index];
    out += "{\"streamGeneration\":" + std::to_string(sample.input_stream_generation) +
           ",\"decoderGeneration\":" + std::to_string(sample.decoder_instance_generation) +
           ",\"fieldSequence\":" + std::to_string(sample.field_sequence) +
           ",\"lineIndex\":" + std::to_string(sample.decoder_line_index) +
           ",\"row\":" + std::to_string(sample.picture_row) +
           ",\"fieldParity\":" + std::to_string(sample.field_parity) +
           ",\"flags\":" + std::to_string(sample.flags) +
           ",\"sourceLineTimeS\":" + std::to_string(sample.source_line_time_s) +
           ",\"rowCompletionTimeS\":" + std::to_string(sample.row_completion_time_s) +
           ",\"luma\":[";
    for (size_t i = 0; i < sample.luma.size(); ++i) {
      if (i) out += ",";
      out += std::to_string(sample.luma[i]);
    }
    out += "]}";
  }
  out += "],\"presentations\":[";
  std::array<OpticalFrameCommit, kOpticalFrameCommitCapacity> presentation_batch{};
  size_t presentation_count = 0;
  uint64_t presentation_drops = 0;
  {
    std::lock_guard<std::mutex> lock(g_optical_frame_commit_mutex);
    while (g_optical_frame_commit_count) {
      presentation_batch[presentation_count++] = g_optical_frame_commits[g_optical_frame_commit_head];
      g_optical_frame_commit_head = (g_optical_frame_commit_head + 1) % kOpticalFrameCommitCapacity;
      --g_optical_frame_commit_count;
    }
    presentation_drops = g_optical_frame_commit_drops;
  }
  for (size_t i = 0; i < presentation_count; ++i) {
    const auto &event = presentation_batch[i];
    if (i) out += ",";
    out += "{\"white\":";
    out += event.white ? "true" : "false";
    out += ",\"frameTimeNs\":" + std::to_string(event.frame_time_ns) +
           ",\"presentationTimeNs\":" + std::to_string(event.presentation_time_ns) +
           ",\"presentFence\":";
    out += event.present_fence ? "true}" : "false}";
  }
  out += "],\"presentationDrops\":" + std::to_string(presentation_drops) + "}";
  return env->NewStringUTF(out.c_str());
}


JNIEXPORT jboolean JNICALL Java_com_fpvdroid_app_Native_startOpticalMeasurement(
    JNIEnv *, jclass, jint row_begin, jint row_end, jint bin_begin, jint bin_end) {
  if (row_begin < 0 || row_end <= row_begin || row_end > OpticalRoiObserver::kMaxRow ||
      bin_begin < 0 || bin_end <= bin_begin ||
      bin_end > static_cast<jint>(OpticalLineSample::kLumaBins) ||
      row_end - row_begin < 12 || bin_end - bin_begin < 4) return JNI_FALSE;

  std::lock_guard<std::mutex> measurement_lock(g_optical_measurement_mutex);
  {
    std::lock_guard<std::mutex> poll_lock(g_optical_line_poll_mutex);
    OpticalLineSample discard;
    while (g_optical_lines.pop(discard)) {}
  }
  {
    std::lock_guard<std::mutex> presentation_lock(g_optical_frame_commit_mutex);
    g_optical_frame_commit_head = g_optical_frame_commit_tail = g_optical_frame_commit_count = 0;
    g_optical_frame_commit_drops = 0;
  }
  const bool new_session = g_optical_new_session.exchange(false, std::memory_order_acq_rel) ||
      !g_optical_measurement || row_begin != g_optical_roi_row_begin ||
      row_end != g_optical_roi_row_end || bin_begin != g_optical_roi_bin_begin ||
      bin_end != g_optical_roi_bin_end;
  if (new_session) {
    OpticalMeasurement::Config config;
    config.roi.row_begin = row_begin;
    config.roi.row_end = row_end;
    config.roi.bin_begin = bin_begin;
    config.roi.bin_end = bin_end;
    auto measurement = std::make_unique<OpticalMeasurement>(config);
    if (!measurement->valid()) {
      g_optical_measurement.reset();
      g_optical_measurement_active = false;
      return JNI_FALSE;
    }
    g_optical_measurement = std::move(measurement);
    g_optical_roi_row_begin = row_begin;
    g_optical_roi_row_end = row_end;
    g_optical_roi_bin_begin = bin_begin;
    g_optical_roi_bin_end = bin_end;
  }
  // finish_run()/abort_run() already reset the per-run correlators while retaining
  // accepted medians. Reuse that session for subsequent samples in this same ROI.
  g_optical_measurement_active = true;
  g_optical_stats_baseline = g_optical_measurement->stats();
  g_optical_measurement_drop_baseline = g_optical_lines.dropped();
  KP_LOGI("optical: native measurement started; ROI rows %d-%d bins %d-%d",
          row_begin, row_end, bin_begin, bin_end);
  return JNI_TRUE;
}

JNIEXPORT jstring JNICALL Java_com_fpvdroid_app_Native_finishOpticalMeasurement(JNIEnv *env, jclass) {
  std::lock_guard<std::mutex> measurement_lock(g_optical_measurement_mutex);
  if (!g_optical_measurement || !g_optical_measurement_active)
    return env->NewStringUTF("{\"accepted\":false,\"reason\":\"measurement not active\"}");

  // The final decoder rows may still be in the SPSC queue when Stop/completion arrives.
  // Drain them under the same lock before flushing the last field, or the final optical
  // evidence would be silently omitted depending on the 33 ms poll phase.
  {
    std::lock_guard<std::mutex> poll_lock(g_optical_line_poll_mutex);
    OpticalLineSample sample;
    while (g_optical_lines.pop(sample)) g_optical_measurement->push_line(sample);
  }
  const bool accepted = g_optical_measurement->finish_run();
  const OpticalSessionSummary summary = g_optical_measurement->summary();
  g_optical_measurement_active = false;
  auto metric_json = [](const OpticalMetricSummary &metric) {
    const auto &latest = metric.latest;
    const auto &samples = metric.samples;
    std::string value = "{\"valid\":";
    value += (latest.valid && samples.valid) ? "true" : "false";
    value += ",\"latestValid\":";
    value += latest.valid ? "true" : "false";
    value += ",\"medianMs\":" + std::to_string(samples.median_ms);
    value += ",\"madMs\":" + std::to_string(samples.mad_ms);
    value += ",\"spread95Ms\":" + std::to_string(samples.spread95_ms);
    value += ",\"samples\":" + std::to_string(samples.count);
    value += ",\"observations\":" + std::to_string(latest.samples);
    value += ",\"agreement\":" + std::to_string(latest.agreement);
    value += ",\"peakMargin\":" + std::to_string(latest.peak_margin);
    value += ",\"ambiguous\":";
    value += latest.ambiguous ? "true}" : "false}";
    return value;
  };
  std::string out = "{\"accepted\":";
  out += accepted ? "true" : "false";
  out += ",\"completedRuns\":" + std::to_string(summary.completed_runs);
  out += ",\"firstChangedRow\":" + metric_json(summary.first_pixel);
  out += ",\"fullFrame\":" + metric_json(summary.full_frame);
  const auto &total_stats = g_optical_measurement->stats();
  OpticalMeasurementStats stats;
  stats.lines_in = total_stats.lines_in - g_optical_stats_baseline.lines_in;
  stats.first_observations = total_stats.first_observations - g_optical_stats_baseline.first_observations;
  stats.full_observations = total_stats.full_observations - g_optical_stats_baseline.full_observations;
  stats.rejected_observations = total_stats.rejected_observations - g_optical_stats_baseline.rejected_observations;
  stats.transitions_recorded = total_stats.transitions_recorded - g_optical_stats_baseline.transitions_recorded;
  stats.transitions_rejected = total_stats.transitions_rejected - g_optical_stats_baseline.transitions_rejected;
  stats.invalidated_runs = total_stats.invalidated_runs - g_optical_stats_baseline.invalidated_runs;
  out += ",\"stats\":{\"linesIn\":" + std::to_string(stats.lines_in);
  out += ",\"lineQueueDrops\":" +
      std::to_string(g_optical_lines.dropped() - g_optical_measurement_drop_baseline);
  out += ",\"firstObservations\":" + std::to_string(stats.first_observations);
  out += ",\"fullObservations\":" + std::to_string(stats.full_observations);
  out += ",\"rejectedObservations\":" + std::to_string(stats.rejected_observations);
  out += ",\"transitionsRecorded\":" + std::to_string(stats.transitions_recorded);
  out += ",\"transitionsRejected\":" + std::to_string(stats.transitions_rejected);
  out += ",\"invalidatedRuns\":" + std::to_string(stats.invalidated_runs) + "}}";
  KP_LOGI("optical: finished accepted=%d firstObs=%zu fullObs=%zu lines=%llu",
          accepted ? 1 : 0, summary.first_pixel.latest.samples, summary.full_frame.latest.samples,
          static_cast<unsigned long long>(stats.lines_in));
  return env->NewStringUTF(out.c_str());
}

JNIEXPORT void JNICALL Java_com_fpvdroid_app_Native_abortOpticalMeasurement(JNIEnv *, jclass) {
  std::lock_guard<std::mutex> measurement_lock(g_optical_measurement_mutex);
  if (g_optical_measurement) g_optical_measurement->abort_run();
  g_optical_measurement_active = false;
}

JNIEXPORT void JNICALL Java_com_fpvdroid_app_Native_setSurface(JNIEnv *env, jclass, jobject surface) {
  if (!g_screen) return;
  g_screen->set_window(surface ? ANativeWindow_fromSurface(env, surface) : nullptr);
}

JNIEXPORT void JNICALL Java_com_fpvdroid_app_Native_redraw(JNIEnv *, jclass) {
  if (g_screen) g_screen->redraw();
}

JNIEXPORT void JNICALL Java_com_fpvdroid_app_Native_setDisplayRefresh(JNIEnv *, jclass, jfloat hz) {
  if (g_screen) g_screen->set_display_hz(hz);
}

JNIEXPORT void JNICALL Java_com_fpvdroid_app_Native_testCard(JNIEnv *, jclass, jboolean on) {
  KP_LOGI("test picture %s", on ? "on" : "off");
  if (on) {
    card_start();
  } else {
    card_stop();
    if (g_screen) g_screen->clear();
  }
}

JNIEXPORT void JNICALL Java_com_fpvdroid_app_Native_log(JNIEnv *env, jclass, jstring msg) {
  KP_LOGI("app: %s", jstring_of(env, msg).c_str());
}

// Keep the picture on screen (dimmed once stale) for up to `ms`, through the close and reopen of a wedged adapter.
JNIEXPORT void JNICALL Java_com_fpvdroid_app_Native_holdPicture(JNIEnv *, jclass, jint ms) {
  if (g_screen) g_screen->hold(ms);
}

// Debug: a switch by name. The radio's own (KP_CONCEAL, KP_FAST_CPUS, KP_APP_GAIN and the decoder's helps in
// decoder_helps.h) are set at once ("0" turns one off; anything else, or nothing, on), and so are the screen's:
// KP_FRONT_BUFFER, KP_PRESENT_ALIGN, KP_PRESENT_MARGIN_US (render/screen.h), and KP_HDZ_PIN (a number: below). Any
// other is an environment variable
// for wifi-sdr / devourer, in place from the next open; an empty value removes it.
JNIEXPORT void JNICALL Java_com_fpvdroid_app_Native_setDebugEnv(JNIEnv *env, jclass, jstring key, jstring value) {
  const std::string k = jstring_of(env, key), v = jstring_of(env, value);
  if (k.empty()) return;
  const bool on = v.empty() || v[0] != '0';
  if (k == "KP_CONCEAL") {
    if (g_radio) g_radio->set_conceal(on);
  } else if (k == "KP_FAST_CPUS") {
    if (g_radio) g_radio->set_fast_cores(on);
  } else if (k == "KP_APP_GAIN") {  // "0": Gain on Auto is the chip's own gain control (Radio::set_app_gain)
    if (g_radio) g_radio->set_app_gain(on);
  } else if (DecoderHelps::known(k)) {  // the decoder's helps (kDecoderHelps): taken here even with no radio
    if (g_radio) g_radio->set_decoder_help(k, on);
  } else if (k == "KP_HDZ_PIN") {  // HDZero's front-end thread on the fastest core: 1 always, 0 never, -1 when one is
    if (g_radio) g_radio->set_hdz_pin(v.empty() ? -1 : std::atoi(v.c_str()));  // faster than the rest
  } else if (k == "KP_DC") {  // "0": the adapter's DC filter left as it is, whatever the Signal tab says
    if (g_radio) g_radio->set_blind_spot_repair_debug(on);  // (blind_spot_repair.h)
  } else if (k == "KP_FRONT_BUFFER") {  // "0": no front-buffer drawing with Vsync off (Screen::allow_front_buffer)
    if (g_screen) g_screen->allow_front_buffer(on);
  } else if (k == "KP_PRESENT_ALIGN") {  // how strips go up (Screen::set_present_align, set_present_margin_us)
    if (g_screen) g_screen->set_present_align(on);
  } else if (k == "KP_PRESENT_MARGIN_US") {
    if (g_screen) g_screen->set_present_margin_us(std::atoi(v.c_str()));
  } else {
    std::lock_guard<std::mutex> l(g_env_m);
    g_env_wanted.emplace_back(k, v);
  }
  KP_LOGI("debug: env %s=%s", k.c_str(), v.c_str());
}

}  // extern "C"
