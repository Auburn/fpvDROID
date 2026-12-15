// fpvDROID: see fpvos.h.
#include "fpvos.h"

#include <algorithm>
#include <cstdio>
#include <atomic>
#include <cstring>

#include "log.h"
#include "../ar8030/ldpc.h"
#include "../fpvos/perf.h"
#include "thread_placement.h"

namespace kp {
namespace {

constexpr size_t kQueue = 12;  // a fifth of a second: more behind than this is not worth showing
constexpr int kOverlayW = 960, kOverlayH = 720;

int64_t now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

}  // namespace

// (diagnosis: what each stage from the radio to the screen has had, and the video itself as it arrived)
std::atomic<unsigned> g_images{0};
std::string g_video_path, g_key_path;

void Fpvos::start(int fd, const std::string &dir) {
  stop();
  g_video_path = dir + (dir.empty() || dir.back() == '/' ? "" : "/") + "video.h265";
  g_key_path = g_video_path.substr(0, g_video_path.find_last_of('/') + 1) + "keyframe.h265";
  _quit = false, _shown = 0, _shown_at = 0, _fps = 0, _fps_from = 0, _fps_at = now_ms(), _polls = 0;
  _started = std::chrono::steady_clock::now();
  {
    std::lock_guard<std::mutex> l(_m);
    _queue.clear();
    _error.clear();
  }
  {
    std::lock_guard<std::mutex> l(_om);
    _osd = {};
    _air_at = 0;
  }
  // The decoder writes into the reader's buffers, which the screen draws from as textures.
  if (AImageReader_newWithUsage(1920, 1080, AIMAGE_FORMAT_PRIVATE, AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE, 5,
                                &_reader) == AMEDIA_OK) {
    AImageReader_ImageListener on{this, image_ready};
    AImageReader_setImageListener(_reader, &on);
  } else {
    _reader = nullptr;
    KP_LOGE("fpvos: no image reader");
  }
  _running = true;
  _thread = std::thread([this] { decode_loop(); });
  _solo.sys_fd = fd;
  _solo.telemetry = [this](const uint8_t *d, size_t n) { telemetry(d, n); };
  _solo.start(dir, [this](const uint8_t *d, size_t n, bool key) { take(d, n, key); }, [] { return true; });
}

void Fpvos::stop() {
  if (!_running) return;
  _solo.stop();  // first: nothing more is queued
  _quit = true;
  _cv.notify_all();
  if (_thread.joinable()) _thread.join();
  close_decoder();
  _screen.drop_pictures();  // the screen lets go of the reader's buffers
  if (_reader) AImageReader_delete(_reader), _reader = nullptr;
  _running = false;
}

void Fpvos::set(int mhz, int power, int standby) {
  _solo.set_channel(mhz);
  _solo.set_air(power, standby);
}

void Fpvos::set_share(int share) { _solo.set_share(share); }

void Fpvos::image_ready(void *self, AImageReader *reader) {
  auto *f = static_cast<Fpvos *>(self);
  AImage *image = nullptr;
  if (AImageReader_acquireLatestImage(reader, &image) != AMEDIA_OK || !image) return;
  g_images++;
  f->_screen.post_picture(image);
}

// From the radio's thread.
void Fpvos::take(const uint8_t *d, size_t n, bool key) {
  {
    std::lock_guard<std::mutex> l(_m);
    // (behind: what waits is dropped, and the picture goes on from here: it mends itself a part at a time, and a
    // keyframe, which used to be waited for here, comes only when the link is joined)
    if (_queue.size() >= kQueue) _queue.clear();
    _queue.push_back({std::vector<uint8_t>(d, d + n), key});
  }
  _cv.notify_one();
}

bool Fpvos::open_decoder() {
  ANativeWindow *window = nullptr;
  if (!_reader || AImageReader_getWindow(_reader, &window) != AMEDIA_OK) return false;
  _codec = AMediaCodec_createDecoderByType("video/hevc");
  if (!_codec) return false;
  AMediaFormat *format = AMediaFormat_new();
  AMediaFormat_setString(format, AMEDIAFORMAT_KEY_MIME, "video/hevc");
  AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_WIDTH, 1920);
  AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_HEIGHT, 1080);
  AMediaFormat_setInt32(format, "low-latency", 1);  // a picture out for each one in (where the decoder knows how)
  AMediaFormat_setInt32(format, "priority", 0);     // real time
  const bool ok = AMediaCodec_configure(_codec, format, window, nullptr, 0) == AMEDIA_OK &&
                  AMediaCodec_start(_codec) == AMEDIA_OK;
  AMediaFormat_delete(format);
  if (!ok) close_decoder();
  return ok;
}

void Fpvos::close_decoder() {
  if (!_codec) return;
  AMediaCodec_stop(_codec);
  AMediaCodec_delete(_codec);
  _codec = nullptr;
}

void Fpvos::decode_loop() {
  pthread_setname_np(pthread_self(), "fpv h265");
  boost_thread("fpvOS video");
  int64_t asked = 0, pts = 0, kept_at = 0;
  if (_start.empty())  // (the last keyframe of an earlier time)
    if (FILE *k = std::fopen(g_key_path.c_str(), "rb")) {
      _start.resize(1u << 20);
      _start.resize(std::fread(_start.data(), 1, _start.size(), k));
      std::fclose(k);
    }
  int pending = 0;  // pictures in the decoder, about
  unsigned n_in = 0, n_key = 0, n_out = 0, n_kb = 0, n_noroom = 0;
  int64_t told = now_ms();
  FILE *video = std::fopen(g_video_path.c_str(), "wb");
  size_t saved = 0;
  while (!_quit) {
    Picture p;
    {
      std::unique_lock<std::mutex> l(_m);
      // (awake to take pictures out while some are in; asleep otherwise)
      _cv.wait_for(l, std::chrono::milliseconds(pending ? 4 : 250), [&] { return _quit || !_queue.empty(); });
      if (_quit) break;
      if (!_queue.empty()) p = std::move(_queue.front()), _queue.pop_front();
    }
    if (p.key && !p.data.empty()) {
      _start = p.data;  // (a decoder begun in the middle starts from it)
      // ... and kept for another time, where it brings its parameter sets (it begins with them: wifi_video.h)
      static const uint8_t vps[5] = {0, 0, 0, 1, 0x40};
      if (now_ms() - kept_at > 5000 && std::search(p.data.begin(), p.data.end(), vps, vps + 5) != p.data.end()) {
        if (FILE *k = std::fopen(g_key_path.c_str(), "wb")) {
          std::fwrite(p.data.data(), 1, p.data.size(), k);
          std::fclose(k);
          kept_at = now_ms();
        }
      }
    }
    const int64_t now = now_ms();
    if (!p.data.empty()) {
      n_in++, n_key += p.key, n_kb += unsigned(p.data.size() / 1024);
      if (video && saved < (40u << 20)) saved += std::fwrite(p.data.data(), 1, p.data.size(), video);
    }
    if (now - told >= 2000) {
      KP_LOGI("fpvos video: %u pictures in (%u keyframes, %u kB), %u decoded, %u images, %u with no room, decoder %s",
              n_in, n_key, n_kb, n_out, g_images.exchange(0), n_noroom, _codec ? "open" : "not open");
      {
        static perf::Threads threads;
        static uint64_t fec_before = 0, fec_calls_before = 0;
        const uint64_t fec = ar8030::Code::spent_us(), calls = ar8030::Code::calls();
        const double secs = double(now - told) / 1000;
        KP_LOGI("fpvos perf (%.1f s): %s; FEC %llu codeword-block calls %.2f ms each (worst %.1f), %.0f%% of a core; busiest threads:%s;%s",
                secs, perf::report(secs).c_str(), (unsigned long long)(calls - fec_calls_before),
                calls > fec_calls_before ? double(fec - fec_before) / 1000.0 / double(calls - fec_calls_before) : 0.0,
                ar8030::Code::worst_us() / 1000.0, double(fec - fec_before) / 1e6 / secs * 100, threads.top(6, secs).c_str(),
                perf::heat().c_str());
        fec_before = fec, fec_calls_before = calls;
      }
      n_in = n_key = n_out = n_kb = n_noroom = 0, told = now;
      if (video) std::fflush(video);
    }
    // (a picture that has stopped, whether nothing more arrives or the decoder has lost its way: a keyframe)
    if (_shown_at && now - _shown_at > 500 && now - asked > 1000) asked = now, _solo.want_key();
    if (!p.data.empty() && !_codec) {
      if (!p.key && !_start.empty()) {  // this one waits while the decoder is given the keyframe
        std::lock_guard<std::mutex> l(_m);
        _queue.push_front(std::move(p));
        p = Picture{_start, true};
      }
      if (!p.key) {
        _solo.want_key();
        continue;
      }
      const bool ok = open_decoder();
      std::lock_guard<std::mutex> l(_m);
      _error = ok ? "" : "This phone has no H.265 decoder that starts";
      if (!ok) continue;
    }
    if (!_codec) continue;
    bool failed = false;
    if (!p.data.empty()) {
      perf::Scope decoder_wait(perf::kDecoderWait);
      ssize_t i = AMediaCodec_dequeueInputBuffer(_codec, 10000);
      // (no room: pictures out make room. One dropped here smears the picture until the air unit's refresh has been round)
      for (int tries = 0; i < 0 && tries < 4; tries++) {
        AMediaCodecBufferInfo made;
        const ssize_t o = AMediaCodec_dequeueOutputBuffer(_codec, &made, 0);
        if (o >= 0) {
          AMediaCodec_releaseOutputBuffer(_codec, size_t(o), true);
          _shown++, _shown_at = now_ms(), n_out++;
          if (pending) pending--;
        }
        i = AMediaCodec_dequeueInputBuffer(_codec, 10000);
      }
      size_t room = 0;
      uint8_t *in = i >= 0 ? AMediaCodec_getInputBuffer(_codec, size_t(i), &room) : nullptr;
      if (in && room >= p.data.size()) {
        std::memcpy(in, p.data.data(), p.data.size());
        failed = AMediaCodec_queueInputBuffer(_codec, size_t(i), 0, p.data.size(), pts += 16667, 0) != AMEDIA_OK;
        pending++;
      } else {  // no room: this picture is lost, and what builds on it
        if (i >= 0) AMediaCodec_queueInputBuffer(_codec, size_t(i), 0, 0, 0, 0);
        n_noroom++;
      }
    }
    AMediaCodecBufferInfo info;
    for (int64_t wait = p.data.empty() ? 0 : 8000; !failed; wait = 0) {
      const ssize_t o = AMediaCodec_dequeueOutputBuffer(_codec, &info, wait);
      if (o >= 0) {
        AMediaCodec_releaseOutputBuffer(_codec, size_t(o), true);
        _shown++, _shown_at = now_ms(), n_out++;
        if (pending) pending--;
      } else if (o == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {  // (the video's size, for the clip's header)
        if (AMediaFormat *f = AMediaCodec_getOutputFormat(_codec)) {
          int32_t w = 0, h = 0, left = 0, right = 0, top = 0, bottom = 0;
          if (AMediaFormat_getInt32(f, "crop-left", &left) && AMediaFormat_getInt32(f, "crop-right", &right) &&
              AMediaFormat_getInt32(f, "crop-top", &top) && AMediaFormat_getInt32(f, "crop-bottom", &bottom))
            w = right - left + 1, h = bottom - top + 1;
          else
            AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_WIDTH, &w), AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_HEIGHT, &h);
          if (w > 0 && h > 0) _width = w, _height = h;
          AMediaFormat_delete(f);
        }
      } else if (o != AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) {
        failed = o != AMEDIACODEC_INFO_TRY_AGAIN_LATER;
        break;
      }
    }
    if (pending > 8 || (p.data.empty() && _shown_at && now - _shown_at > 500)) pending = 0;
    if (failed) {  // damaged beyond it: made again at the next keyframe
      KP_LOGW("fpvos: the video decoder failed, starting it again");
      close_decoder();
      pending = 0;
      _solo.want_key();
    }
  }
  if (video) std::fclose(video);
}

// From the radio's thread: the flight controller's OSD and the air unit's report of itself.
void Fpvos::telemetry(const uint8_t *d, size_t n) {
  std::lock_guard<std::mutex> l(_om);
  const uint64_t reports = _osd.air().count;
  const bool fresh = _osd.push(d, n);
  if (_osd.air().count != reports) _air_at = now_ms();
  if (!fresh || !_osd_shown || !_font.has_font()) return;
  hdz::Osd grid{};
  grid.cols = ar8030::OsdScreen::kCols, grid.rows = ar8030::OsdScreen::kRows;
  for (int r = 0; r < grid.rows; r++)
    for (int c = 0; c < grid.cols; c++) {
      const uint8_t v = _osd.screen().cell[r][c];
      grid.cell[r][c] = v == ' ' ? 0 : v;
    }
  // The same screen again is not drawn and uploaded again, save once a second (the screen hides one left too long)
  const int64_t now = now_ms();
  if (now - _drawn_at < 1000 && !std::memcmp(grid.cell, _drawn.cell, sizeof grid.cell)) return;
  _drawn = grid, _drawn_at = now;
  _overlay.assign(size_t(kOverlayW) * kOverlayH * 4, 0);
  _font.draw(grid, _overlay.data(), kOverlayW, kOverlayH);
  _screen.post_overlay(_overlay, kOverlayW, kOverlayH);
}

std::string Fpvos::status_json() {
  const app::Solo::Status s = _solo.status();
  const int64_t now = now_ms();
  if (now - _fps_at >= 1000) {
    const uint64_t shown = _shown;
    _fps = (shown - _fps_from) * 1000.0 / (now - _fps_at), _fps_from = shown, _fps_at = now;
  }
  // (the app's watch for a dead radio goes by "banks": while the adapter is being opened there are none to count)
  const bool opening = (s.state == app::Solo::Status::Waiting || s.state == app::Solo::Status::Opening) &&
                       std::chrono::steady_clock::now() - _started < std::chrono::seconds(25);
  const uint64_t banks = opening || s.state == app::Solo::Status::Off ? ++_polls : _solo.banks() + _polls;
  static const char *const kState[] = {"off", "waiting", "opening", "listening", "linked", "error"};
  int temp = ar8030::AirReport::kNoTemp, power = 0, low = -1;
  float dbm = 0;
  {
    std::lock_guard<std::mutex> l(_om);
    if (_air_at && now - _air_at < 5000) temp = _osd.air().temp_c, power = _osd.air().power, low = _osd.air().low_power, dbm = _osd.air().dbm;
  }
  std::string error;
  {
    std::lock_guard<std::mutex> l(_m);
    error = _error;
  }
  if (s.state == app::Solo::Status::Error) error = s.detail;
  for (char &c : error)
    if (c == '"' || c == '\\' || uint8_t(c) < 32) c = ' ';
  // A break of the picture, with what the link was doing: what there is to tell its cause by.
  const bool stopped = _shown_at && now - _shown_at >= 1000;
  if (stopped != _stopped) {
    if (stopped)
      KP_LOGW("fpvos: picture stopped (%.0f%% of blocks read, MCS %d, air unit %d C, %.1f dBm)", s.read * 100, s.rate,
              temp == ar8030::AirReport::kNoTemp ? -1 : temp, dbm);
    else
      KP_LOGI("fpvos: picture back after %.1f s", (now - _stopped_at) / 1000.0);
    _stopped = stopped, _stopped_at = now - 1000;
  }
  char out[640];
  std::snprintf(out, sizeof out,
                "{\"open\":true,\"usb3\":true,\"mode\":\"watch\",\"rx_state\":\"running\",\"banks\":%llu,"
                "\"fpvos\":{\"state\":\"%s\",\"mhz\":%d,\"mbits\":%.2f,\"read\":%.3f,\"rate\":%d,\"lost\":%llu,\"fps\":%.1f,\"live\":%s,"
                "\"bind_left\":%d,\"can_bind\":%s,\"temp\":%d,\"power\":%d,\"low_power\":%d,\"dbm\":%.1f,\"error\":\"%.300s\"}}",
                static_cast<unsigned long long>(banks), kState[s.state], s.mhz, s.mbits, s.read, s.rate, static_cast<unsigned long long>(s.lost), _fps,
                _shown_at && now - _shown_at < 1000 ? "true" : "false", _solo.bind_left(),
                _solo.can_bind() ? "true" : "false", temp == ar8030::AirReport::kNoTemp ? -1000 : temp, power, low, dbm,
                error.c_str());
  return out;
}

}  // namespace kp
