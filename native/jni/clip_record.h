// fpvDROID: a clip of the picture, for analog, HDZero and fpvOS alike. The screen's thread draws each new picture once
// more into the encoder's surface, and a thread of this class's writes the MP4, so that storage that stalls does not
// stall the live picture. It outlives the radio: a break in the link leaves the clip going on.
#pragma once

#include <media/NdkMediaFormat.h>
#include <media/NdkMediaMuxer.h>
#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

#include "log.h"

#include <media/NdkMediaCodec.h>
#include <android/native_window.h>

namespace kp {

// The picture as it is on the screen (fpvOS: with the flight controller's OSD), encoded by the phone's encoder from
// surface() (render/screen.h, set_recorder).
class ClipRecorder {
public:
  ~ClipRecorder() { stop(); }

  // fd: the file, read and write; kept (duplicated) until stop().
  // width, height: the video's own.
  bool start(int fd, int width, int height) {
    std::lock_guard<std::mutex> l(_m);
    if (_codec) return false;
    _fd = dup(fd);
    if (_fd < 0) return false;
    // HEVC where the phone's encoder takes it (a software one, where that is all there is, refuses this size), else
    // H.264. No pixel passes through the CPU: the screen's thread draws the decoder's buffer into the encoder's surface.
    const int rate = bit_rate(width, height);
    const char *mime = "video/hevc";
    if (!open(mime, width, height, rate)) {
      mime = "video/avc";
      if (!open(mime, width, height, rate)) {
        KP_LOGE("clip: no encoder for a %dx%d clip", width, height);
        drop();
        return false;
      }
    }
    _written = 0, _failed = false, _ending = false;
    char *name = nullptr;
    AMediaCodec_getName(_codec, &name);
    KP_LOGI("clip: started (%s %dx%d, %d Mbit/s, %s)", mime, width, height, rate / 1000000, name ? name : "?");
    if (name) AMediaCodec_releaseName(_codec, name);
    _thread = std::thread([this] { run(); });
    return true;
  }

  ANativeWindow *surface() const { return _surface; }

  // The pictures written, the file complete when this returns; -1: it could not be written. Nothing may be drawing
  // into surface() any more.
  int stop() {
    std::lock_guard<std::mutex> l(_m);
    if (!_codec) return -1;
    _ending = true;
    AMediaCodec_signalEndOfInputStream(_codec);
    _thread.join();
    drop();
    KP_LOGI("clip: stopped: %d pictures written%s", _written, _failed ? ", and it failed" : "");
    return _failed ? -1 : _written;
  }

private:
  // Well above the air unit's own few Mbit/s, so that encoding it again costs next to nothing: 16 Mbit/s for 1080p,
  // in proportion for other sizes, no less than 12 (analog noise is hard to encode).
  static int bit_rate(int width, int height) {
    return int(std::max<int64_t>(12000000, int64_t(16000000) * width * height / (1920 * 1080)));
  }

  bool open(const char *mime, int width, int height, int rate) {
    if (_surface) ANativeWindow_release(_surface), _surface = nullptr;
    if (_codec) AMediaCodec_delete(_codec);
    _codec = AMediaCodec_createEncoderByType(mime);
    if (!_codec) return false;
    AMediaFormat *f = AMediaFormat_new();
    AMediaFormat_setString(f, AMEDIAFORMAT_KEY_MIME, mime);
    AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_WIDTH, width);
    AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_HEIGHT, height);
    AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_COLOR_FORMAT, 0x7F000789);  // from a surface
    AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_BIT_RATE, rate);
    AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_FRAME_RATE, 60);
    AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_I_FRAME_INTERVAL, 1);
    const bool ok = AMediaCodec_configure(_codec, f, nullptr, nullptr, AMEDIACODEC_CONFIGURE_FLAG_ENCODE) == AMEDIA_OK &&
                    AMediaCodec_createInputSurface(_codec, &_surface) == AMEDIA_OK && AMediaCodec_start(_codec) == AMEDIA_OK;
    AMediaFormat_delete(f);
    return ok;
  }

  void drop() {
    if (_codec) AMediaCodec_stop(_codec), AMediaCodec_delete(_codec);
    if (_surface) ANativeWindow_release(_surface);
    if (_fd >= 0) close(_fd);
    _codec = nullptr, _surface = nullptr, _fd = -1;
  }

  void run() {
    setpriority(PRIO_PROCESS, 0, 10);  // (writing the clip gives way to the picture's decoding)
    AMediaMuxer *mux = AMediaMuxer_new(_fd, AMEDIAMUXER_OUTPUT_FORMAT_MPEG_4);
    ssize_t track = -1;
    int64_t first = -1;
    bool started = false;
    int idle = 0, errors = 0, outputs = 0;
    while (mux) {
      AMediaCodecBufferInfo info{};
      const ssize_t o = AMediaCodec_dequeueOutputBuffer(_codec, &info, 10000);
      if (o == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED && !started) {
        AMediaFormat *f = AMediaCodec_getOutputFormat(_codec);
        track = AMediaMuxer_addTrack(mux, f);
        AMediaFormat_delete(f);
        started = track >= 0 && AMediaMuxer_start(mux) == AMEDIA_OK;
        if (!started) _failed = true;
      }
      if (o != AMEDIACODEC_INFO_TRY_AGAIN_LATER && o < 0 && o != AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED &&
          errors++ < 5)
        KP_LOGI("clip: encoder says %d (%s)", int(o), o == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED ? "format" : "error");
      if (o >= 0 && outputs++ == 0) KP_LOGI("clip: encoder's first output");
      if (o < 0) {  // (an encoder that never says it has ended must not keep stop() waiting)
        if (o != AMEDIACODEC_INFO_TRY_AGAIN_LATER) std::this_thread::sleep_for(std::chrono::milliseconds(5));  // (nor spin)
        if (_ending && ++idle > 200) break;
        continue;
      }
      idle = 0;
      size_t size = 0;
      const uint8_t *out = AMediaCodec_getOutputBuffer(_codec, size_t(o), &size);
      if (started && out && info.size > 0 && !(info.flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG)) {
        if (first < 0) first = info.presentationTimeUs;
        info.presentationTimeUs -= first;
        if (AMediaMuxer_writeSampleData(mux, size_t(track), out, &info) != AMEDIA_OK) _failed = true;
        else _written++;
      }
      AMediaCodec_releaseOutputBuffer(_codec, size_t(o), false);
      if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) break;
    }
    KP_LOGI("clip: encoder gave %d outputs, muxer %s", outputs, started ? "started" : "not started");
    if (!mux) _failed = true;
    if (mux) {
      if (_written && AMediaMuxer_stop(mux) != AMEDIA_OK) _failed = true;
      AMediaMuxer_delete(mux);
    }
  }

  std::mutex _m;
  std::thread _thread;
  AMediaCodec *_codec = nullptr;
  ANativeWindow *_surface = nullptr;
  std::atomic<bool> _ending{false};
  bool _failed = false;  // (the writing thread's, read after it ends)
  int _written = 0, _fd = -1;
};

}  // namespace kp
