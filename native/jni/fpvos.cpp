// fpvDROID: see fpvos.h.
#include "fpvos.h"

#include <algorithm>
#include <cstdio>
#include <atomic>
#include <cstring>

#include "log.h"
#include "../ar8030/ldpc.h"
#include "../fpvos/hevc.h"
#include "../fpvos/perf.h"
#include "thread_placement.h"

namespace kp {
namespace {

constexpr size_t kQueue = 12;  // a fifth of a second: more behind than this is not worth showing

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
  _strips = 1, _overlap = 0;
  for (int k = 0; k < ar8030::kStripsMost; k++) _part[k].self = this, _part[k].k = k;
  _screen.set_front_suppressed(true);  // full-frame H.265 needs tear-free buffered presentation
  open_reader(0);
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
  for (int k = 0; k < ar8030::kStripsMost; k++) {
    close_decoder(k);
    if (_part[k].reader) AImageReader_setImageListener(_part[k].reader, nullptr);
  }
  _screen.drop_pictures();  // the screen lets go of the readers' buffers
  _screen.set_front_suppressed(false);
  std::lock_guard<std::mutex> l(_im);
  for (Part &p : _part) {
    for (AImage *i : p.made) AImage_delete(i);
    p.made.clear();
    if (p.reader) AImageReader_delete(p.reader), p.reader = nullptr;
  }
  _running = false;
}

void Fpvos::set(int mhz, int power, int standby) {
  _solo.set_channel(mhz);
  _solo.set_air(power, standby);
}

void Fpvos::set_share(int share) { _solo.set_share(share); }

// A strip is posted with the others of its picture: they share its time.
void Fpvos::image_ready(void *part, AImageReader *reader) {
  auto *p = static_cast<Part *>(part);
  Fpvos *f = p->self;
  std::lock_guard<std::mutex> l(f->_im);
  for (AImage *image = nullptr; AImageReader_acquireNextImage(reader, &image) == AMEDIA_OK && image; image = nullptr) {
    p->made.push_back(image);
    if (p->made.size() > 2) AImage_delete(p->made.front()), p->made.pop_front();
  }
  const int n = f->_strips;
  if (n < 1 || p->k >= n) return;
  const auto time = [](AImage *i) {
    int64_t t = 0;
    AImage_getTimestamp(i, &t);
    return t;
  };
  for (size_t a = f->_part[0].made.size(); a--;) {  // the newest picture that every strip of is in
    const int64_t t = time(f->_part[0].made[a]);
    size_t at[ar8030::kStripsMost] = {a};
    int k = 1;
    for (; k < n; k++) {
      const std::deque<AImage *> &made = f->_part[k].made;
      size_t i = 0;
      while (i < made.size() && time(made[i]) != t) i++;
      if (i == made.size()) break;
      at[k] = i;
    }
    if (k < n) continue;
    AImage *set[ar8030::kStripsMost];
    for (k = 0; k < n; k++) {
      std::deque<AImage *> &made = f->_part[k].made;
      set[k] = made[at[k]];
      for (size_t i = 0; i < at[k]; i++) AImage_delete(made[i]);  // older than what is shown
      made.erase(made.begin(), made.begin() + std::ptrdiff_t(at[k]) + 1);
    }
    g_images++;
    f->_shown++, f->_shown_at = now_ms(), f->_n_out++;
    f->_screen.post_picture(set, n, f->_overlap);
    return;
  }
}

// From the radio's thread.
void Fpvos::take(const uint8_t *d, size_t n, bool key) {
  {
    std::lock_guard<std::mutex> l(_m);
    // (behind: what waits is dropped, and a keyframe is requested so the decoder mends immediately)
    if (_queue.size() >= kQueue * size_t(std::max(1, int(_strips)))) {
      _queue.clear();
      _solo.want_key();
    }
    _queue.push_back({std::vector<uint8_t>(d, d + n), key});
  }
  _cv.notify_one();
}

bool Fpvos::open_reader(int k) {
  Part &p = _part[k];
  if (p.reader) return true;
  // (held at once: three by the screen and two waiting for their strips)
  AImageReader *reader = nullptr;
  if (AImageReader_newWithUsage(1920, 1080, AIMAGE_FORMAT_PRIVATE, AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE, 7,
                                &reader) != AMEDIA_OK) {
    KP_LOGE("fpvos: no image reader");
    return false;
  }
  p.reader = reader;
  AImageReader_ImageListener on{&p, image_ready};
  AImageReader_setImageListener(reader, &on);
  return true;
}

bool Fpvos::open_decoder(int k) {
  Part &p = _part[k];
  ANativeWindow *window = nullptr;
  if (!open_reader(k) || AImageReader_getWindow(p.reader, &window) != AMEDIA_OK) return false;
  p.codec = AMediaCodec_createDecoderByType("video/hevc");
  if (!p.codec) return false;
  AMediaFormat *format = AMediaFormat_new();
  AMediaFormat_setString(format, AMEDIAFORMAT_KEY_MIME, "video/hevc");
  AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_WIDTH, 1920);
  AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_HEIGHT, 1080);
  AMediaFormat_setInt32(format, "low-latency", 1);  // a picture out for each one in (where the decoder knows how)
  AMediaFormat_setInt32(format, "priority", 0);     // real time
  const bool ok = AMediaCodec_configure(p.codec, format, window, nullptr, 0) == AMEDIA_OK &&
                  AMediaCodec_start(p.codec) == AMEDIA_OK;
  AMediaFormat_delete(format);
  if (!ok) close_decoder(k);
  return ok;
}

void Fpvos::close_decoder(int k) {
  Part &p = _part[k];
  p.pending = 0;
  if (p.codec) {
    AMediaCodec_stop(p.codec);
    AMediaCodec_delete(p.codec);
    p.codec = nullptr;
  }
  std::lock_guard<std::mutex> l(_im);
  for (AImage *i : p.made) AImage_delete(i);
  p.made.clear();
}

// The pictures a decoder has ready go to its buffers. wait_us: for the first of them.
void Fpvos::drain(int k, int64_t wait_us) {
  Part &p = _part[k];
  AMediaCodecBufferInfo info;
  for (int64_t wait = wait_us; p.codec; wait = 0) {
    const ssize_t o = AMediaCodec_dequeueOutputBuffer(p.codec, &info, wait);
    if (o >= 0) {
      AMediaCodec_releaseOutputBuffer(p.codec, size_t(o), true);
      if (p.pending) p.pending--;
    } else if (o == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {  // (the video's size, for the clip's header)
      if (AMediaFormat *f = AMediaCodec_getOutputFormat(p.codec)) {
        int32_t w = 0, h = 0, left = 0, right = 0, top = 0, bottom = 0;
        if (AMediaFormat_getInt32(f, "crop-left", &left) && AMediaFormat_getInt32(f, "crop-right", &right) &&
            AMediaFormat_getInt32(f, "crop-top", &top) && AMediaFormat_getInt32(f, "crop-bottom", &bottom))
          w = right - left + 1, h = bottom - top + 1;
        else
          AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_WIDTH, &w), AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_HEIGHT, &h);
        const int n = std::max(1, int(_strips));
        if (!k && w > 0 && h > 0) _width = w, _height = h * n - 2 * _overlap * (n - 1);
        AMediaFormat_delete(f);
      }
    } else if (o != AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) {
      if (o != AMEDIACODEC_INFO_TRY_AGAIN_LATER) {  // damaged beyond it: made again at the next keyframe
        KP_LOGW("fpvos: the video decoder failed, starting it again");
        close_decoder(k);
        _solo.want_key();
      }
      return;
    }
  }
}

// Whether a picture brings all three parameter sets (VPS, SPS, PPS), so that a decoder can start from it. MEASURED on
// 2026-12-16: a damaged keyframe whose first bytes still looked like a VPS was kept (1136 bytes, its parameter sets
// mostly zeros), and every later 10 MHz run started from it and showed nothing.
static bool starts_a_decoder(const std::vector<uint8_t> &d) {
  for (uint8_t type : {uint8_t(0x40), uint8_t(0x42), uint8_t(0x44)}) {
    const uint8_t unit[5] = {0, 0, 1, type, 0x01};
    if (std::search(d.begin(), d.end(), unit, unit + 5) == d.end()) return false;
  }
  return true;
}

void Fpvos::decode_loop() {
  pthread_setname_np(pthread_self(), "fpv h265");
  boost_thread("fpvOS video");
  int64_t asked = 0, kept_at = 0;
  if (_start.empty())  // (the last keyframe of an earlier time)
    if (FILE *k = std::fopen(g_key_path.c_str(), "rb")) {
      _start.resize(1u << 20);
      _start.resize(std::fread(_start.data(), 1, _start.size(), k));
      std::fclose(k);
      if (!starts_a_decoder(_start)) _start.clear();
    }
  int64_t serial = 0;  // a picture's time, the same for its strips
  int said_picture = -1;
  unsigned n_in = 0, n_key = 0, n_kb = 0, n_noroom = 0;
  _n_out = 0;
  int64_t told = now_ms();
  // Gate raw H.265 flash dump and /proc+/sys perf scraping behind debug env flags so normal flight has zero disk/sysfs stalls.
  const bool dump_video = std::getenv("FPVOS_DUMP_VIDEO") != nullptr;
  const bool log_perf = std::getenv("FPVOS_PERF") != nullptr;
  FILE *video = dump_video ? std::fopen(g_video_path.c_str(), "wb") : nullptr;
  size_t saved = 0;
  while (!_quit) {
    Picture p;
    {
      std::unique_lock<std::mutex> l(_m);
      // (awake to take pictures out while some are in; asleep otherwise)
      int pending = 0;
      for (const Part &part : _part) pending += part.pending;
      _cv.wait_for(l, std::chrono::milliseconds(pending ? 4 : 250), [&] { return _quit || !_queue.empty(); });
      if (_quit) break;
      if (!_queue.empty()) p = std::move(_queue.front()), _queue.pop_front();
    }
    // A strip goes to a decoder of its own (ar8030/stream.h puts its number before it).
    ar8030::Strip strip{};
    const bool tagged = !p.data.empty() && ar8030::strip_of(p.data.data(), p.data.size(), strip);
    const int k = tagged ? strip.index : 0;
    if (tagged) {
      if (said_picture < 0) _strips = 0;  // (from whole pictures: how many there are comes with the last)
      if (strip.picture != said_picture) {
        serial += said_picture < 0 ? 1 : std::max(1, (strip.picture - said_picture) & 0x3fff);
        said_picture = strip.picture;
      }
      if (strip.last) _overlap = strip.overlap, _strips = k + 1;
    } else if (!p.data.empty()) {
      serial++;
      if (said_picture >= 0) {
        said_picture = -1;
        for (int i = 1; i < ar8030::kStripsMost; i++) close_decoder(i);
      }
      _strips = 1, _overlap = 0;
    }
    Part &part = _part[k];
    if (p.key && !p.data.empty() && !tagged) {
      _start = p.data;  // (a decoder begun in the middle starts from it)
      // ... and kept for another time, where it brings its parameter sets (it begins with them: wifi_video.h)
      if (now_ms() - kept_at > 5000 && starts_a_decoder(p.data)) {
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
      if (video && !k && saved < (40u << 20)) saved += std::fwrite(p.data.data(), 1, p.data.size(), video);
    }
    if (now - told >= 2000) {
      KP_LOGI("fpvos video: %u pictures in (%u keyframes, %u kB), %u decoded, %u images, %u with no room, decoder %s",
              n_in, n_key, n_kb, _n_out.exchange(0), g_images.exchange(0), n_noroom, _part[0].codec ? "open" : "not open");
      if (log_perf) {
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
      n_in = n_key = n_kb = n_noroom = 0, told = now;
      if (video) std::fflush(video);
    }
    // (a picture that has stopped, whether nothing more arrives or the decoder has lost its way: a keyframe)
    if (_shown_at && now - _shown_at > 500 && now - asked > 1000) asked = now, _solo.want_key();
    // Another size or mode: a decoder of its own. One that carried on kept the old description, and a 720p picture was
    // then drawn over the top of the last 1080p one, whose bottom stayed.
    // Only trust an SPS change from an intact keyframe (VPS+SPS+PPS present) so a damaged packet cannot thrash MediaCodec.
    if (p.key && starts_a_decoder(p.data)) {
      if (std::vector<uint8_t> said = app::sps_of(p.data); !said.empty() && said != part.sps) {
        if (part.codec && !part.sps.empty()) {
          KP_LOGI("fpvos: the video's description changed: the decoder starts again");
          close_decoder(k);
        }
        part.sps = std::move(said);
      }
    }
    if (!p.data.empty() && !part.codec) {
      if (!p.key && !tagged && !_start.empty()) {  // this one waits while the decoder is given the keyframe
        std::lock_guard<std::mutex> l(_m);
        _queue.push_front(std::move(p));
        p = Picture{_start, true};
        serial--;  // (it is counted when it comes round again)
      }
      if (!p.key) {
        _solo.want_key();
        continue;
      }
      const bool ok = open_decoder(k);
      std::lock_guard<std::mutex> l(_m);
      _error = ok ? "" : "This phone has no H.265 decoder that starts";
      if (!ok) {
        if (tagged) KP_LOGW("fpvos: no decoder for strip %d: whole pictures asked for", k), _solo.set_strips(1);
        continue;
      }
    }
    if (!p.data.empty() && part.codec) {
      perf::Scope decoder_wait(perf::kDecoderWait);
      ssize_t i = AMediaCodec_dequeueInputBuffer(part.codec, tagged ? 2000 : 5000);
      // (no room: pictures out make room without stalling other strips)
      for (int tries = 0; i < 0 && part.codec && tries < 3; tries++) {
        drain(k, 0);
        if (part.codec) i = AMediaCodec_dequeueInputBuffer(part.codec, 5000);
      }
      if (!part.codec) continue;
      size_t room = 0;
      uint8_t *in = i >= 0 ? AMediaCodec_getInputBuffer(part.codec, size_t(i), &room) : nullptr;
      if (in && room >= p.data.size()) {
        std::memcpy(in, p.data.data(), p.data.size());
        if (AMediaCodec_queueInputBuffer(part.codec, size_t(i), 0, p.data.size(), serial * 16667, 0) == AMEDIA_OK)
          part.pending++;
        else {
          close_decoder(k);
          _solo.want_key();
        }
      } else {  // no room: this picture is lost, and what builds on it
        if (i >= 0) AMediaCodec_queueInputBuffer(part.codec, size_t(i), 0, 0, 0, 0);
        n_noroom++;
      }
    }
    bool more_queued = false;
    {
      std::lock_guard<std::mutex> l(_m);
      more_queued = !_queue.empty();
    }
    // (with strips or queued frames, never block in drain)
    for (int i = 0; i < ar8030::kStripsMost; i++) {
      drain(i, i == k && !tagged && !more_queued && !p.data.empty() ? 4000 : 0);
      if (_part[i].pending > 8 || (p.data.empty() && _shown_at && now - _shown_at > 500)) _part[i].pending = 0;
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
  if (!_osd_shown) return _screen.post_overlay(nullptr);
  if (!fresh || !_font.font_serial()) return;
  hdz::Osd grid{};
  grid.cols = ar8030::OsdScreen::kCols, grid.rows = ar8030::OsdScreen::kRows;
  for (int r = 0; r < grid.rows; r++)
    for (int c = 0; c < grid.cols; c++) {
      const uint8_t v = _osd.screen().cell[r][c];
      grid.cell[r][c] = v == ' ' ? 0 : v;
    }
  // Unchanged screen: refresh overlay timestamp without re-rendering or re-uploading the bitmap.
  const int64_t now = now_ms();
  if (_drawn_at && !std::memcmp(grid.cell, _drawn.cell, sizeof grid.cell)) {
    if (now - _drawn_at >= 1000) _drawn_at = now, _screen.touch_overlay();
    return;
  }
  _drawn = grid, _drawn_at = now;
  _screen.post_overlay(_osd_layer.update(_font, grid));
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
  int temp = ar8030::AirReport::kNoTemp, power = 0, low = -1, low_setting = -1;
  int strips = 0, strips_most = 0;
  uint32_t has = 0;
  bool fine_power = false;
  float dbm = 0;
  std::string modes, model;
  {
    std::lock_guard<std::mutex> l(_om);
    const ar8030::AirReport &ar = _osd.air();
    modes = fpvos::video_modes_string(ar).substr(0, 320);
    model = ar.model.substr(0, 31);
    has = ar.has;
    fine_power = ar.fine_power;
    low_setting = ar.low_setting;
    strips = ar.strips;
    strips_most = ar.strips_most;
    if (_air_at && now - _air_at < 5000) {
      temp = ar.temp_c;
      power = ar.power;
      low = ar.low_power;
      dbm = ar8030::calibrated_dbm(ar);
    }
  }
  const auto sanitize = [](std::string &str) {
    for (char &c : str)
      if (c == '"' || c == '\\' || uint8_t(c) < 32) c = ' ';
  };
  std::string error;
  {
    std::lock_guard<std::mutex> l(_m);
    error = _error;
  }
  if (s.state == app::Solo::Status::Error) error = s.detail;
  sanitize(error);
  sanitize(model);
  sanitize(modes);
  const std::string bind_state = _solo.bind_state();
  const int bind_left = _solo.bind_left();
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
  char out[1536];
  std::snprintf(
      out, sizeof out,
      "{\"open\":true,\"usb3\":true,\"mode\":\"watch\",\"rx_state\":\"running\",\"banks\":%llu,"
      "\"fpvos\":{\"state\":\"%s\",\"mhz\":%d,\"mbits\":%.2f,\"read\":%.3f,\"rate\":%d,\"lost\":%llu,\"fps\":%.1f,"
      "\"live\":%s,\"narrow\":%d,\"bind_left\":%d,\"bind_state\":\"%s\",\"can_bind\":%s,\"foreign\":%s,"
      "\"temp\":%d,\"power\":%d,\"low_power\":%d,\"low_setting\":%d,\"dbm\":%.1f,\"model\":\"%s\",\"has\":%u,"
      "\"fine_power\":%s,\"strips\":%d,\"strips_most\":%d,\"modes\":\"%s\",\"error\":\"%.300s\"}}",
      static_cast<unsigned long long>(banks), kState[s.state], s.mhz, s.mbits, s.read, s.rate,
      static_cast<unsigned long long>(s.lost), _fps, _shown_at && now - _shown_at < 1000 ? "true" : "false", s.narrow,
      bind_left, bind_state.c_str(), _solo.can_bind() ? "true" : "false", s.foreign ? "true" : "false",
      temp == ar8030::AirReport::kNoTemp ? -1000 : temp, power, low, low_setting, dbm, model.c_str(),
      static_cast<unsigned>(has), fine_power ? "true" : "false", strips, strips_most, modes.c_str(), error.c_str());
  return out;
}

}  // namespace kp
