// fpvDROID desktop: the render loop. See screen.h.
//
// One look after another, for as long as there is something to show: what the others have handed over is weighed under
// the lock, and whatever may take time (the Display, all of it) is done with the lock let go. What counts most goes
// first: the picture's new lines, then a piece of the menu's image, then sleep. A display that is behind is waited for
// before the lines are taken, not after, so that the strips that come meanwhile go up together.
#include "screen.h"

#ifdef _WIN32
#include <windows.h>
#pragma comment(lib, "user32")
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include "handover.h"
#include "latency.h"
#include "log.h"
#include "no_signal.h"
#include "test_card.h"
#include "video_std.h"

namespace kp::desk {

namespace {

using Clock = std::chrono::steady_clock;

constexpr double kNever = 1e18;

// The picture's rules, as on the phone (native/render/screen.h)
constexpr double kStaleSeconds = 1.2;   // no frame for this long: the picture is not live any more ...
constexpr float kFadeSeconds = 0.5f;    // ... and fades into the card over this, dimming on the way ...
constexpr float kStaleBright = 0.6f;    // ... to this; while held (hold()) it stays up, only dimmed
constexpr double kFadeStep = 0.008;     // a fade's steps: each draws all of the window, a strip between two does not
constexpr double kQuietSeconds = 0.12;  // clear(): the old picture's frames still on their way are refused so long
constexpr int kLogEvery = 10;           // one second's numbers in this many go into the log too

constexpr size_t kPieceBytes = 1 << 20;     // of the menu's image between two looks at the picture: 0.13 ms (MEASURED,
                                            // Direct3D on an RTX 3080 Ti), and the copy made of it first
constexpr int kRoomMs = 50;                 // the display is asked for room for this long at a time ...
constexpr double kNoRoomSeconds = 0.25;     // ... and after this long the picture's lines are no longer kept for it
constexpr double kLongestDue = 0.05;        // a present is never put off further than this
// The next try after a present that showed nothing, and after a display that was lost or could not be made: twice as
// long each time
constexpr double kSkipFirst = 0.004, kSkipLongest = 0.25, kMakeFirst = 0.1, kMakeLongest = 2;
constexpr auto kLetGo = std::chrono::seconds(5);  // attach() and the destructor wait no longer than this

double now_s() { return std::chrono::duration<double>(Clock::now().time_since_epoch()).count(); }
Clock::time_point at_time(double s) {
  return Clock::time_point(std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(s)));
}

// The last two milliseconds before a present that is due. On Windows a condition variable's wait ends 0.7 ms late, and
// one in twenty 1.4 (MEASURED, with the timers at 1 ms); a timer of this kind 0.3.
class Nap {
public:
  static constexpr double kLongest = 0.002;
#ifdef _WIN32
  Nap() : _timer(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS)) {}
  ~Nap() {
    if (_timer) CloseHandle(_timer);
  }
  void until(double t) {
    LARGE_INTEGER d;
    d.QuadPart = -static_cast<LONGLONG>((t - now_s()) * 1e7);  // (negative: from now, in 100 ns)
    if (d.QuadPart >= 0) return;
    if (_timer && SetWaitableTimer(_timer, &d, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(_timer, 20);
    else std::this_thread::sleep_until(at_time(t));
  }

private:
  HANDLE _timer;
#else
  void until(double t) { std::this_thread::sleep_until(at_time(t)); }
#endif
};

int64_t area(const RectI &r) { return r.empty() ? 0 : int64_t(r.width()) * r.height(); }

// Parts of the window, as a few rectangles that hold all of them.
class Parts {
public:
  void add(RectI r) {
    if (r.empty()) return;
    // one rectangle for two that are no smaller apart (one in the other, side by side, mostly the same)
    for (size_t i = 0; i < _r.size();) {
      const RectI both = _r[i].with(r);
      if (area(both) > area(_r[i]) + area(r)) {
        i++;
        continue;
      }
      r = both;
      _r.erase(_r.begin() + static_cast<std::ptrdiff_t>(i));
      i = 0;
    }
    _r.push_back(r);
    if (_r.size() > kMost) join_two();
  }
  void add(const Parts &o) {
    for (const RectI &r : o._r) add(r);
  }
  bool any() const { return !_r.empty(); }
  void clear() { _r.clear(); }
  const std::vector<RectI> &list() const { return _r; }

  // The first lines of one of them, this many bytes of pixels or a line, which are then no longer in it.
  RectI bite(int64_t bytes) {
    RectI &r = _r.back(), b = r;
    b.y1 = static_cast<int>(std::min<int64_t>(r.y1, r.y0 + std::max<int64_t>(1, bytes / (int64_t(r.width()) * 4))));
    r.y0 = b.y1;
    if (r.empty()) _r.pop_back();
    return b;
  }

private:
  static constexpr size_t kMost = 8;
  // the two that take in the least besides, as one
  void join_two() {
    size_t a = 0, b = 1;
    int64_t least = INT64_MAX;
    for (size_t i = 0; i < _r.size(); i++)
      for (size_t j = i + 1; j < _r.size(); j++)
        if (const int64_t more = area(_r[i].with(_r[j])) - area(_r[i]) - area(_r[j]); more < least)
          least = more, a = i, b = j;
    const RectI both = _r[a].with(_r[b]);
    _r.erase(_r.begin() + static_cast<std::ptrdiff_t>(b));
    _r.erase(_r.begin() + static_cast<std::ptrdiff_t>(a));
    add(both);
  }
  std::vector<RectI> _r;
};

// Whether there is a picture, and how much of it is up against the card.
class Fade {
public:
  float gain = 0, bright = 1;  // the picture against the card; the picture's own
  bool shown = false;          // a picture is up: live, or held

  // At `now`: live: a frame came within kStaleSeconds; held: hold() holds.
  void look(double now, bool live, bool held) {
    shown = live || (held && shown);  // (a held picture goes when the hold runs out and the fade can begin)
    // a live picture all the way up; a stale one dimmed (never brightened) and, unless it is held, gone into the card
    const float gain_to = live ? 1.f : held ? gain : 0.f, bright_to = live ? 1.f : std::min(bright, kStaleBright);
    if (gain == gain_to && (bright == bright_to || gain == 0)) {
      _step_t = kNever;
      return;
    }
    if (_step_t == kNever) _step_t = now - kFadeStep;  // it begins with a step
    if (now < next_step()) return;
    // a live picture comes up four times as fast as a stale one goes
    const float step = static_cast<float>(std::min(now - _step_t, 0.05)) / kFadeSeconds;
    const auto toward = [step](float v, float to) {
      return v < to ? std::min(to, v + 4 * step) : std::max(to, v - step);
    };
    gain = toward(gain, gain_to);
    bright = toward(bright, bright_to);
    _step_t = now;
  }
  void gone() {
    gain = 0;
    shown = false;
  }
  // When the next step is due: kNever if no fade is under way.
  double next_step() const { return _step_t == kNever ? kNever : _step_t + kFadeStep; }

private:
  double _step_t = kNever;  // the latest step of the fade under way
};

RectI pixels(const Rect &r) {  // the clip as it is drawn: display/reference.cpp
  const auto whole = [](float v) { return static_cast<int>(std::lround(v)); };
  return {whole(r.x), whole(r.y), whole(r.x + r.w), whole(r.y + r.h)};
}

// The part of the window that is drawn from the lines [lo, hi) of an image of `lines` lines laid out over the picture's
// place. A pixel whose middle lies t lines down the image is made of the lines floor(t - 0.5) - 1 to floor(t - 0.5) + 2
// (Catmull-Rom: four of them), so line j is in the pixels from t = j - 1.5 to j + 2.5, and the lines [lo, hi) are in
// those from lo - 1.5 to hi + 1.5. Two lines either way, then: a GPU's sampling is not exact to the last bit; and a
// pixel more for its rounding of the edges. The plain linear filter reaches one line.
RectI band(const Composition &c, int lines, int lo, int hi) {
  const float line = c.picture.h / static_cast<float>(lines), pad = 2 * line + 1;
  const RectI r{static_cast<int>(std::floor(c.picture.x)), static_cast<int>(std::floor(c.picture.y + lo * line - pad)),
                static_cast<int>(std::ceil(c.picture.x + c.picture.w)),
                static_cast<int>(std::ceil(c.picture.y + hi * line + pad))};
  return r.cut(pixels(c.clip)).cut({0, 0, c.width, c.height});
}

const char *path_name(Display::Path p) {
  return p == Display::Path::Direct ? "direct" : p == Display::Path::Composited ? "composited" : "path not known";
}

struct Size {
  int w = 0, h = 0;
  bool empty() const { return w <= 0 || h <= 0; }
  bool operator==(const Size &) const = default;
};

}  // namespace

struct Screen::Impl {
  Impl(Factory make, std::function<void()> on_thread) : _make(std::move(make)), _on_thread(std::move(on_thread)) {
    _th = std::thread([this] { loop(); });
  }

  // ---- the others' side ----

  // f() under the lock, and the render thread told of it. f may say that nothing changed (false).
  template <class F>
  void tell(F &&f) {
    {
      std::lock_guard l(_m);
      if (!f()) return;
      _news++;
    }
    _cv.notify_one();
  }

  // What the render thread is to do before the others may go on (attach, the end): waited for, but not for ever, since
  // a graphics driver may never come back from a call.
  // On Windows this must also be a wait that lets messages through. The render thread's calls into DXGI (a present, a
  // swap chain made or let go) may send the window a message and wait for the answer, and the window is this thread's:
  // were it to sleep here, each would wait for the other. Messages that other threads SENT are answered inside the
  // PeekMessage below; those POSTED (input, timers, the title bar's) stay in the queue for the toolkit's own loop, so
  // nothing of the app runs from here but the window's own procedure. That may call resize() or redraw(): the lock is
  // let go for it. Neither X11, Wayland nor Metal has the render thread wait for the window's thread.
  template <class Pred>
  bool wait_for_render(std::unique_lock<std::mutex> &l, Pred &&done) {
    const auto end = Clock::now() + kLetGo;
    while (!_done.wait_for(l, std::chrono::milliseconds(2), done)) {
      if (Clock::now() > end) return false;
#ifdef _WIN32
      l.unlock();
      MSG m;
      PeekMessageW(&m, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
      l.lock();
#endif
    }
    return true;
  }

  uint64_t post(const Frame &f, bool from_card) {
    if (f.width <= 0 || f.height <= 0 || f.y0 < 0 || f.y1 <= f.y0 || f.y1 > f.height) return 0;
    uint64_t id = 0;
    const double now = now_s();
    tell([&] {
      if (now < _quiet_until || from_card != _card_on) return false;
      _hold_until = 0;
      _frame_t = now;
      id = _handover.post(f, now);
      return true;
    });
    return id;
  }

  void set_ui(const uint8_t *rgba, int width, int height, size_t stride, const RectI *changed, int n) {
    if (!rgba || width <= 0 || height <= 0) {
      tell([&] { return std::exchange(_ui_on, false); });
      return;
    }
    bool fresh;  // the first after none: all of it is new, whatever `changed` says
    {
      std::lock_guard l(_m);
      fresh = !_ui_on;
      _ui_writing++;
    }
    {
      std::lock_guard u(_ui_m);
      const Size size{width, height};
      const RectI whole{0, 0, width, height};
      const size_t line = static_cast<size_t>(width) * 4;
      if (_ui_in.size != size) {
        _ui_in.px.resize(line * height);
        _ui_in.size = size;
        fresh = true;
      }
      const auto take = [&](RectI r) {
        r = r.cut(whole);
        if (r.empty()) return;
        for (int y = r.y0; y < r.y1; y++)
          std::memcpy(&_ui_in.px[y * line + r.x0 * 4], rgba + y * stride + static_cast<size_t>(r.x0) * 4,
                      static_cast<size_t>(r.width()) * 4);
        if (!fresh) _ui_in.changed.add(r);
      };
      if (fresh || n < 0) {
        if (fresh) _ui_in.made++;
        take(whole);
      } else {
        for (int i = 0; i < n; i++) take(changed[i]);
      }
    }
    tell([&] {
      _ui_writing--;
      _ui_new = _ui_on = true;
      return true;
    });
  }

  void set_test_card(bool on) {
    std::lock_guard c(_card_m);
    if (on == _card_th.joinable()) return;
    tell([&] {
      _card_on = on;
      return true;
    });
    if (!on) {
      _card_cv.notify_all();
      _card_th.join();
      return;
    }
    _card_th = std::thread([this] {
      std::vector<uint8_t> px;
      const int w = kPictureWidth, h = kNtsc.window.frame_lines();
      for (int tick = 1;; tick++) {
        kp::test_card(px, w, h, tick);
        const double now = now_s();
        post(Frame{.data = px.data(), .width = w, .height = h, .y0 = 0, .y1 = h, .times = {now, now}}, true);
        std::unique_lock l(_m);
        if (_card_cv.wait_for(l, std::chrono::milliseconds(33), [this] { return !_card_on; })) return;
      }
    });
  }

  // ---- the render thread's ----

  void loop() {
    if (_on_thread) _on_thread();
    std::unique_lock l(_m);
    while (!_stop) {
      if (_win_done != _win_seq) {
        let_go(l);
        continue;
      }
      const double now = now_s(), again = look(now);
      if (!_ui_on) {
        _ui_ready = false;
        _ui_todo.clear();
        _ui_batch.clear();
      }
      if (_redraw) {
        _redraw = false;
        _all = true;
        _skips = 0;
        _skip_until = 0;
      }
      if (_size.empty() || !_display) {  // nothing to draw on
        drain();
        const bool could = _win.kind != NativeWindow::Kind::None && !_size.empty();
        if (could && now >= _make_at) make(l);
        else sleep(l, std::min(could ? _make_at : kNever, again));
        continue;
      }
      if (_size != _size_is || _vsync != _vsync_is) {
        set_up(l);
        continue;
      }
      if (now < _skip_until) {  // it showed nothing just now (hidden, most likely)
        drain();
        sleep(l, std::min(_skip_until, again));
        continue;
      }
      const Composition c = composition();
      const bool lines = _handover.came().rows.any();
      if (!_all && c == _up && !_changed.any() && !lines && !card_is_old(c)) {
        _due = 0;
        if (ui_waits()) ui_piece(l);
        else sleep(l, again);
        continue;
      }
      // when it is to go up; what comes until then goes with it, and the menu's image has the time
      const uint64_t seen = _news;
      const double at = present_at(l);
      if (_news != seen) continue;
      if (const double wait = at - now_s(); wait > 0) {
        if (ui_waits()) {
          ui_piece(l);
        } else if (wait > Nap::kLongest) {
          sleep(l, std::min(at - Nap::kLongest, again));
        } else {
          l.unlock();
          _nap.until(at);
          l.lock();
        }
        continue;
      }
      if (!_room) {
        const int ms = ui_waits() ? 0 : kRoomMs;
        l.unlock();
        _room = _display->wait_room(ms);
        l.lock();
        if (!_room) {
          if (_no_room_since <= 0) _no_room_since = now;
          if (now - _no_room_since > kNoRoomSeconds) drain();
          if (ui_waits()) ui_piece(l);
          continue;
        }
        _no_room_since = 0;
      }
      if (_stop || _win_done != _win_seq || _size != _size_is) continue;
      show(l);
      if (ui_waits()) ui_piece(l);
    }
    l.unlock();
    _display.reset();
    l.lock();
    _ended = true;
    _done.notify_all();
  }

  // (under the lock, and every change of state is told under it: nothing can be missed between the look and the sleep)
  void sleep(std::unique_lock<std::mutex> &l, double until) {
    if (until >= kNever) _cv.wait(l);
    else _cv.wait_until(l, at_time(until));
  }

  // The window before let go, and the next one taken note of.
  void let_go(std::unique_lock<std::mutex> &l) {
    const uint64_t seq = _win_seq;
    const NativeWindow next = _win_next;
    l.unlock();
    _display.reset();
    l.lock();
    _win = next;
    _win_done = seq;
    _make_at = 0;
    _fails = 0;
    _trouble.clear();
    _status = {};
    _done.notify_all();
  }

  void make(std::unique_lock<std::mutex> &l) {
    const Size size = _size;
    const bool vsync = _vsync;
    l.unlock();
    std::string why;
    std::unique_ptr<Display> d = _make(_win, size.w, size.h, vsync, why);
    if (d) {
      KP_LOGI("screen: %s, %d x %d", d->name(), size.w, size.h);
      _display = std::move(d);
      _size_is = size;
      _vsync_is = vsync;
      fresh_display();
    }
    l.lock();
    if (_display) _status.display = _display->name();
    else lose(l, why.empty() ? "no display" : why);
  }

  // The display is gone, or did not come: another one a little later.
  void lose(std::unique_lock<std::mutex> &l, std::string why) {
    l.unlock();
    KP_LOGW("screen: %s", why.c_str());
    _display.reset();
    l.lock();
    _trouble = std::move(why);
    _status = {};
    _make_at = now_s() + std::min(kMakeFirst * (1 << std::min(_fails++, 10)), kMakeLongest);
  }

  // The window's size, Vsync.
  void set_up(std::unique_lock<std::mutex> &l) {
    const Size size = _size;
    const bool vsync = _vsync, sized = size != _size_is;
    l.unlock();
    bool well = true;
    if (vsync != _vsync_is) _display->set_vsync(vsync);
    _vsync_is = vsync;
    if (sized) {
      well = _display->resize(size.w, size.h);
      _size_is = size;
      if (well) ui_whole();
    }
    _hz = _display->refresh_hz();
    l.lock();
    _status.refresh_hz = _hz;
    _room = false;
    if (sized) _all = true, _skip_until = 0, _skips = 0;
    if (!well) lose(l, std::string(_display->name()) + ": no picture at the window's new size");
  }

  // Nothing is on this display yet, or in its textures. (Not under the lock.)
  void fresh_display() {
    _all = _picture_stale = true;
    _card_label.clear();
    _card_size = {};
    _layer.reset();
    _room = false;
    _no_room_since = 0;
    _skips = 0;
    _skip_until = _due = _slot_t = 0;
    _hz = _display->refresh_hz();
    _lat.forget();
    ui_whole();
  }

  // Under the lock: what the time and the others' words make of the picture. When time alone will change it again (a
  // fade's next step, the picture grown stale, the hold run out) is returned.
  double look(double now) {
    if (_cleared) {
      _cleared = false;
      if (_fade.shown) _picture_generation.fetch_add(1, std::memory_order_relaxed);
      _fade.gone();
      _picture.rgbx.clear();
    }
    const double stale_t = _frame_t > 0 ? _frame_t + kStaleSeconds : 0;
    const bool live = now < stale_t, held = now < _hold_until, was = _fade.shown;
    _fade.look(now, live, held);
    if (_fade.shown != was) _picture_generation.fetch_add(1, std::memory_order_relaxed);
    return std::min(_fade.next_step(), live ? stale_t : held ? _hold_until : kNever);
  }

  // The picture's new lines taken where they cannot be shown: all of it goes up when it can be, and those lines' delays
  // are nobody's.
  void drain() {
    if (!_handover.came().rows.any()) return;
    _handover.take(_picture);
    _all = _picture_stale = true;
    _due = 0;
  }

  Composition composition() const {
    Composition c{.width = _size_is.w, .height = _size_is.h};
    const float w = static_cast<float>(c.width), h = static_cast<float>(c.height);
    c.clip = {0, 0, w, h};
    if (_stage.w > 0 && _stage.h > 0) {
      const float x0 = std::clamp(_stage.x, 0.f, w), y0 = std::clamp(_stage.y, 0.f, h);
      c.clip = {x0, y0, std::clamp(_stage.x + _stage.w, x0, w) - x0, std::clamp(_stage.y + _stage.h, y0, h) - y0};
    }
    c.picture = c.card = layout(c.clip, _view.aspect, _view.fit, std::max(_view.scale, 0.01f));
    c.gain = _fade.gain;
    c.bright = c.gain > 0 ? _fade.bright : 1;
    c.adjust = _adjust;
    c.ui = _ui_on && _ui_ready;
    return c;
  }

  // When what is waiting may be presented (steady clock, s; 0: now). The display says so once for each present: asked
  // again when that time has come, one that names the compositor's next look would name the one after.
  double present_at(std::unique_lock<std::mutex> &l) {
    const bool whole = _handover.came().whole, now_please = whole || _all, lines = _handover.came().rows.any();
    l.unlock();
    if (!now_please && _due <= 0) {
      const double now = now_s(), due = _display->due(now);
      _due_said = due > 0;
      _due = due > 0 ? std::min(due, now + kLongestDue) : now;
    }
    double at = now_please ? 0 : _due;
    // A compositor takes one frame a refresh, and more than that make it late (on the phone each was shown a refresh
    // later): never two within one, also where the display does not say when. A picture that comes whole gets a little
    // less than a refresh: a camera's clock a touch faster than the screen's would have each wait longer than the one
    // before.
    if ((now_please || !_due_said) && _slot_t > 0 && _display->path() == Display::Path::Composited)
      at = std::max(at, _slot_t + (whole ? 0.9 : 1) * refresh_s());
    if (!now_please && !lines) at = std::max(at, with_picture());
    l.lock();
    return at;
  }

  // Where a present takes a whole refresh (Vsync on, or a compositor that takes one frame each) and pictures come
  // whole, what the menu alone has changed goes up with the next of them, if one is about to come: a present of its
  // own would have that picture wait for the refresh after. MEASURED on a 60 Hz screen, a graph drawn 10 times a second
  // beside 60 pictures a second: they waited 2 to 10 ms, some 15; with no menu 0.3. Until when it waits (0: it need
  // not): the time that picture has to be a little late, and the last moments of a wait, which nothing ends (Nap).
  double with_picture() {
    if (_whole_every <= 0 || (!_vsync_is && _display->path() != Display::Path::Composited)) return 0;
    const double next = _whole_t + _whole_every, latest = next + refresh_s() / 2 + Nap::kLongest, now = now_s();
    return now + refresh_s() > next && now < latest ? latest : 0;
  }

  double refresh_s() const { return 1 / (_hz > 0 ? _hz : 60.); }

  // What is new up to the display, and presented.
  void show(std::unique_lock<std::mutex> &l) {
    const double t0 = now_s();
    look(t0);
    _handover.take(_picture);
    const Composition c = composition();
    const bool new_card = card_is_old(c);
    if (new_card) {
      _card_label = _label;
      _card_size = card_size(c);
    }
    l.unlock();

    _due = 0;
    bool all = std::exchange(_all, false) || c != _up;
    Parts parts = std::exchange(_changed, {});
    const NewRows &came = _picture.came;
    const int h = _picture.height;
    if (came.rows.any()) {
      const double every = came.posted_t - _whole_t;
      _whole_every = came.whole && every < 0.1 ? every : 0;
      if (came.whole) _whole_t = came.posted_t;
    }
    if (_picture_stale && !_picture.rgbx.empty()) {
      _display->picture(_picture.rgbx.data(), _picture.width, h, 0, h);
      _picture_stale = false;
      all = true;
    } else {
      for (const Rows &r : came.rows.part)
        if (!r.empty()) {
          _display->picture(_picture.rgbx.data(), _picture.width, h, r.lo, r.hi);
          if (c.gain > 0) parts.add(band(c, h, r.lo, r.hi));
        }
    }
    // What lies over the picture: which of its lines changed is asked for here, before the display takes them (it may
    // find more by then: those are named at the next look).
    if (_picture.layer != _layer) {
      _layer = _picture.layer;
      _layer_seen = 0;
      if (_layer) _layer->changes(_layer_seen, [](int, int, const uint8_t *) {});
      if (c.gain > 0) parts.add(band(c, 1, 0, 1));
    } else if (_layer) {
      _layer->changes(_layer_seen, [&](int lo, int hi, const uint8_t *) {
        if (c.gain > 0) parts.add(band(c, _layer->height, lo, hi));
      });
    }
    _display->layer(_layer);
    if (new_card) {
      std::vector<uint8_t> px;
      no_signal_card(px, _card_size.w, _card_size.h, _card_label);
      _display->card(px.data(), _card_size.w, _card_size.h);
      all = true;
    }

    if (!all && !parts.any()) {  // all of it lies outside the window
      l.lock();
      return;
    }
    const double t1 = now_s();
    const int n = all ? -1 : static_cast<int>(parts.list().size());
    const Display::Presented p = _display->present(c, parts.list().data(), n);
    const double t2 = now_s(), t = p.t > 0 ? p.t : t2;
    _room = false;
    switch (p.result) {
      case Display::Presented::Result::Ok:
        _up = c;
        _skips = _fails = 0;
        // (one a little late has the next no later: a refresh would else go by with nothing new every so often)
        _slot_t = t - _slot_t - refresh_s() >= 0 && t - _slot_t < 1.5 * refresh_s() ? _slot_t + refresh_s() : t;
        if (came.rows.any())
          _lat.presented({.t = t, .id = _display->gives_shown_times() ? p.id : 0, .expected = p.expected,
                          .posted = came.posted_t, .swap_ms = static_cast<float>((t2 - t1) * 1e3)},
                         came.lines);
        _draws.push_back(static_cast<float>((t2 - t0) * 1e3));
        break;
      case Display::Presented::Result::Skipped:
        _all = true;
        _skip_until = t2 + std::min(kSkipFirst * (1 << std::min(_skips++, 10)), kSkipLongest);
        break;
      case Display::Presented::Result::Lost: break;
    }
    if (_display->gives_shown_times()) _lat.poll(t2, [this](uint64_t id) { return _display->shown_at(id); });
    const Display::Path path = _display->path();
    second_over(t2, path);
    l.lock();
    if (p.result == Display::Presented::Result::Lost) {
      lose(l, std::string(_display->name()) + " was lost");
      return;
    }
    _trouble.clear();
    _status.path = path;
    _status.refresh_hz = _hz;
  }

  // The card is made on the CPU, in 36 ms (MEASURED, 960 x 720): only when it is to be seen, and is another one than
  // before. It has the picture's shape and 720 lines; half of them where it is shown small, for a filter that takes in
  // two.
  Size card_size(const Composition &c) const {
    const int h = c.card.h < 480 ? 360 : 720;
    return {std::clamp(static_cast<int>(std::lround(h * std::max(_view.aspect, 0.1f))), h / 2, h * 8 / 3), h};
  }
  bool card_is_old(const Composition &c) const {
    return c.gain < 1 && (_label != _card_label || card_size(c) != _card_size);
  }

  // Once a second: that second's numbers, every kLogEvery of them into the log too.
  void second_over(double now, Display::Path path) {
    if (now - _second_t < 1) return;
    const double seconds = _second_t > 0 ? now - _second_t : 1;
    _second_t = now;
    _hz = _display->refresh_hz();
    LatencyStats s = _lat.take(now, _hz);
    float mean = 0, slow = 0;
    if (!_draws.empty()) {
      for (const float d : _draws) mean += d / static_cast<float>(_draws.size());
      const auto at = _draws.begin() + static_cast<std::ptrdiff_t>(_draws.size() * 99 / 100);
      std::nth_element(_draws.begin(), at, _draws.end());
      slow = *at;
    }
    if (s.presents > 0 && ++_seconds % kLogEvery == 0)
      KP_LOGI("%s; %s, %.2f ms a present (99%% %.2f)", latency_log(s, _lat.take_tail()).c_str(), path_name(path), mean,
              slow);
    // straight to the screen, not waiting for its refresh: what is handed over is seen as the screen's scan reaches it
    s.front = path == Display::Path::Direct && !_vsync_is;
    std::lock_guard l(_m);
    _stats = s;
    _stats_t = now;
    _status.presents = static_cast<int>(std::lround(static_cast<double>(_draws.size()) / seconds));
    _status.draw_ms = mean;
    _status.draw_slow_ms = slow;
    _draws.clear();
  }

  // ---- the menu's image, on the render thread: a copy of its own, which goes up in pieces. What a batch of them
  // changed is presented when the last one is up, so that the menu does not come in slices (and so that with Vsync on,
  // where a present is a refresh, it does not take a refresh a piece). ----

  // Under the lock: there is some of it to take up, nobody is writing it just now, and the display was not lost.
  bool ui_waits() const { return _display && _ui_on && _ui_writing == 0 && (_ui_new || _ui_todo.any()); }

  void ui_piece(std::unique_lock<std::mutex> &l) {
    // (with some of the last batch still to go up, what has changed since is not looked at yet: it stays new)
    if (!_ui_todo.any()) _ui_new = false;
    l.unlock();
    RectI piece;
    {
      std::unique_lock u(_ui_m, std::try_to_lock);
      if (u && _ui_seen != _ui_in.made) {  // another image
        _ui_seen = _ui_in.made;
        _ui_in.changed.clear();
        _ui_todo.clear();
        _ui_todo.add({0, 0, _size_is.w, _size_is.h});
        _ui_batch = _ui_todo;
      } else if (u && !_ui_todo.any()) {
        for (const RectI &r : _ui_in.changed.list()) _ui_todo.add(r.cut({0, 0, _size_is.w, _size_is.h}));
        _ui_in.changed.clear();
        _ui_batch = _ui_todo;
      }
      if (u && _ui_todo.any()) {
        piece = _ui_todo.bite(kPieceBytes);
        copy_ui(piece);
      }
    }
    if (!piece.empty()) {
      _display->ui(_ui_px.data(), _size_is.w, _size_is.h, static_cast<size_t>(_size_is.w) * 4, &piece, 1);
      if (!_ui_todo.any()) {
        _changed.add(_ui_batch);
        _ui_batch.clear();
        _ui_ready = true;
      }
    }
    l.lock();
  }

  // The window or the display is another one: all of the image at once, at the window's size as the display wants it.
  // One that is not made for that size yet lies in the top left corner until it is. (Not under _m.)
  void ui_whole() {
    {
      std::lock_guard u(_ui_m);
      if (!_ui_in.made) return;  // there never was a menu
      const RectI whole{0, 0, _size_is.w, _size_is.h};
      _ui_px.assign(static_cast<size_t>(whole.x1) * whole.y1 * 4, 0);
      copy_ui(whole);
      _ui_seen = _ui_in.made;
      _ui_in.changed.clear();
    }
    _ui_todo.clear();
    _ui_batch.clear();
    _ui_ready = true;
    const RectI whole{0, 0, _size_is.w, _size_is.h};
    _display->ui(_ui_px.data(), whole.x1, whole.y1, static_cast<size_t>(whole.x1) * 4, &whole, 1);
  }

  // Under _ui_m: rectangle r of what the main thread gave, clear where that has nothing.
  void copy_ui(const RectI &r) {
    const size_t to = static_cast<size_t>(_size_is.w) * 4, from = static_cast<size_t>(_ui_in.size.w) * 4;
    if (_ui_px.size() != to * _size_is.h) _ui_px.assign(to * _size_is.h, 0);
    const RectI has = r.cut({0, 0, _ui_in.size.w, _ui_in.size.h});
    for (int y = r.y0; y < r.y1; y++) {
      if (has != r) std::memset(&_ui_px[y * to + static_cast<size_t>(r.x0) * 4], 0, static_cast<size_t>(r.width()) * 4);
      if (y < has.y1 && !has.empty())
        std::memcpy(&_ui_px[y * to + static_cast<size_t>(has.x0) * 4],
                    &_ui_in.px[y * from + static_cast<size_t>(has.x0) * 4], static_cast<size_t>(has.width()) * 4);
    }
  }

  const Factory _make;
  const std::function<void()> _on_thread;

  // ---- handed over, under _m ----
  mutable std::mutex _m;
  std::condition_variable _cv, _done;  // the render thread's sleep; attach()'s and the destructor's
  uint64_t _news = 0;                  // counts what the others have said
  bool _stop = false, _ended = false;
  NativeWindow _win_next;
  uint64_t _win_seq = 0, _win_done = 0;
  Size _size;
  bool _redraw = false, _cleared = false, _vsync = false, _card_on = false;
  PictureHandover _handover;
  double _frame_t = 0;                      // when the latest frame came; 0: none since clear()
  double _quiet_until = 0, _hold_until = 0;
  ViewOpts _view;
  PictureAdjust _adjust;                    // set_adjust
  Rect _stage;                              // empty: all of the window
  std::string _label;
  bool _ui_on = false, _ui_new = false;     // there is a menu; it has changed
  int _ui_writing = 0;                      // set_ui is at it
  // ... and for them
  std::string _trouble;
  Status _status;
  LatencyStats _stats;
  double _stats_t = 0;
  std::atomic<int64_t> _picture_generation{0};

  // ---- the menu's image as the main thread gave it, under a lock of its own: copying all of a large one takes
  // milliseconds, which no strip should wait for ----
  std::mutex _ui_m;
  struct {
    std::vector<uint8_t> px;
    Size size;
    uint64_t made = 0;  // counts the images that were new as a whole
    Parts changed;      // since the render thread's last look
  } _ui_in;

  // ---- the test card's thread ----
  std::mutex _card_m;  // whoever starts or stops it
  std::condition_variable _card_cv;
  std::thread _card_th;

  // ---- the render thread's own ----
  std::unique_ptr<Display> _display;
  NativeWindow _win;
  Size _size_is;           // the display's
  bool _vsync_is = false;
  int _fails = 0;          // displays that were lost or did not come, since the last that showed something
  double _make_at = 0;
  Fade _fade;
  TakenPicture _picture;           // the picture in hand, whole
  bool _picture_stale = false;     // the display has not got all of it
  std::shared_ptr<const PictureLayer> _layer;
  uint64_t _layer_seen = 0;
  Size _card_size;
  std::string _card_label;
  Composition _up;                 // as it was presented last
  bool _all = false;               // all of the window is to be drawn
  Parts _changed;                  // ... or these parts of it, besides what the picture's lines change
  bool _room = false;              // the display has said it has room, and nothing was presented since
  double _no_room_since = 0;
  double _due = 0;                 // when what is waiting goes up (0: not asked yet) ...
  bool _due_said = false;          // ... which the display has said, not "now"
  double _slot_t = 0;              // the last present's place in the row of the screen's refreshes
  double _whole_t = 0, _whole_every = 0;  // the last picture that came whole: when, and how long after the one before
                                          // (0: they come in strips, or too seldom to wait for)
  int _skips = 0;                  // presents in a row that showed nothing
  double _skip_until = 0;
  Nap _nap;
  std::vector<uint8_t> _ui_px;     // the menu's image, the window's size
  uint64_t _ui_seen = 0;
  Parts _ui_todo, _ui_batch;       // still to be taken up; what of the window that will have changed
  bool _ui_ready = false;          // the display has all of an image
  LatencyMeter _lat;
  float _hz = 0;
  double _second_t = 0;
  uint64_t _seconds = 0;
  std::vector<float> _draws;       // ms each

  std::thread _th;
};

// ---- what screen.h promises ----

Screen::Screen(Factory make, std::function<void()> on_thread)
    : _i(std::make_unique<Impl>(std::move(make), std::move(on_thread))) {}

Screen::~Screen() {
  _i->set_test_card(false);
  std::unique_lock l(_i->_m);
  _i->_stop = true;
  _i->_news++;
  _i->_cv.notify_one();
  const bool ended = _i->wait_for_render(l, [this] { return _i->_ended; });
  l.unlock();
  if (ended) {
    _i->_th.join();
    return;
  }
  // stuck in the graphics driver: left there with what it works on, so that the app can end all the same
  KP_LOGE("screen: the render thread does not end");
  _i->_th.detach();
  static_cast<void>(_i.release());
}

void Screen::attach(const NativeWindow &w, int width, int height) {
  std::unique_lock l(_i->_m);
  _i->_win_next = w;
  _i->_size = {width, height};
  const uint64_t want = ++_i->_win_seq;
  _i->_news++;
  _i->_cv.notify_one();
  if (!_i->wait_for_render(l, [&] { return _i->_win_done >= want; }))
    KP_LOGE("screen: the render thread does not let go of the window");
}

void Screen::resize(int width, int height) {
  _i->tell([&] {
    if (std::exchange(_i->_size, {width, height}) == Size{width, height}) return false;
    return _i->_redraw = true;  // (also where it was nothing for a while, and is now what it was)
  });
}

void Screen::redraw() {
  _i->tell([&] { return _i->_redraw = true; });
}

std::string Screen::trouble() const {
  std::lock_guard l(_i->_m);
  return _i->_trouble;
}

uint64_t Screen::post(const Frame &f) { return _i->post(f, false); }

void Screen::hold(int ms) {
  _i->tell([&] {
    _i->_hold_until = ms > 0 ? now_s() + ms * 1e-3 : 0;
    return true;
  });
}

void Screen::clear() {
  _i->tell([&] {
    const double now = now_s();
    if (now < _i->_hold_until) return false;
    _i->_handover.clear();
    _i->_frame_t = 0;
    _i->_quiet_until = now + kQuietSeconds;
    return _i->_cleared = true;
  });
}

int64_t Screen::picture_generation() const { return _i->_picture_generation.load(std::memory_order_relaxed); }

void Screen::set_vsync(bool on) {
  _i->tell([&] { return std::exchange(_i->_vsync, on) != on; });
}

void Screen::set_view(const ViewOpts &v) {
  _i->tell([&] { return std::exchange(_i->_view, v) != v; });
}

void Screen::set_adjust(const PictureAdjust &a) {
  const PictureAdjust in = a.clamped();
  _i->tell([&] { return std::exchange(_i->_adjust, in) != in; });
}

void Screen::set_stage(const Rect &stage) {
  _i->tell([&] { return std::exchange(_i->_stage, stage) != stage; });
}

void Screen::set_card_label(const std::string &label) {
  _i->tell([&] { return std::exchange(_i->_label, label) != label; });
}

void Screen::set_ui(const uint8_t *rgba, int width, int height, size_t stride, const RectI *changed, int n) {
  _i->set_ui(rgba, width, height, stride, changed, n);
}

void Screen::test_card(bool on) { _i->set_test_card(on); }

Screen::Status Screen::status() const {
  std::lock_guard l(_i->_m);
  Status s = _i->_status;
  if (now_s() - _i->_stats_t > 2) s.presents = 0, s.draw_ms = s.draw_slow_ms = 0;  // nothing was drawn since
  return s;
}

LatencyStats Screen::latency() const {
  std::lock_guard l(_i->_m);
  return _i->_stats;
}

}  // namespace kp::desk
