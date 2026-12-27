// fpvDROID desktop, Linux: when to hand the picture to a compositor that puts one frame a refresh on the screen.
// Whatever is handed over between two of its frames waits for the next; what comes a moment too late waits a whole
// refresh. So the strips that have come go up together, once a refresh, as late as still makes it.
//
// How late that is no compositor says: KWin and Mutter start a few milliseconds before the refresh, Weston seven, Sway,
// unless it is told otherwise, right after the refresh before. It is learnt from when presents were on the screen
// (Wayland's wp_presentation): each that makes the refresh it was meant for lets the next go up a little later, each
// that misses it makes them go up sooner by more. The steps are so that about one in kMisses comes to miss.
#pragma once
#include <cstdint>
#include <deque>

namespace kp::desk {

class FramePacer {
public:
  static constexpr int kMisses = 500;
  static constexpr double kKeptS = 1;  // without a present shown for this long, when the refreshes are is not known

  // When what is waiting should go up; 0, or a time gone by: now. Asked as often as the caller likes.
  double due(double now);
  // Present `id`, whose drawing began at `began`. The refresh it is expected on the screen with (0: not known).
  double presented(uint64_t id, double began);
  // Present `id` was on the screen at `at`, and refreshes are `period` apart (0: they are not even).
  void shown(uint64_t id, double at, double period);
  // ... or never was: a later one took its place.
  void dropped(uint64_t id);
  void forget();  // another screen, or another way to it

  double period() const { return _period; }
  double lead() const { return _lead; }  // how long before its refresh a present is begun, as learnt so far

private:
  struct Aimed {
    uint64_t id;
    double refresh;  // the one it was meant for
    double lead;     // ... and how long before it that it was begun
  };
  double refresh_after(double t) const;  // the first refresh at t or later
  double grace() const;                  // begun this long after its time, a present still tells how late is too late
  bool known(double now) const { return _period > 0 && now - _at < kKeptS; }
  void in_time();
  void late(uint64_t id);

  double _at = 0, _period = 0;               // a refresh, and the time between two
  double _lead = 0;
  double _aim = 0, _aim_refresh = 0;         // what due() said last: the time, and the refresh it is for (0: used)
  double _taken = 0;                         // the refresh the latest present was for
  bool _settled = false;                     // the lead has been found: small steps from here on
  int _in_a_row = 0, _on_time = 0;           // presents that were late without one in time between, and the reverse
  uint64_t _latest = 0, _answered = 0;       // the latest present; ... when the last late one was known of
  std::deque<Aimed> _wait;                   // presents begun as due() said, not known yet to have been shown
};

}  // namespace kp::desk
