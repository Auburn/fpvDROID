// fpvDROID desktop: one of it at a time, because there is one adapter and one settings file. A second start brings the
// first one's window to the front, and ends. (one_app_win.cpp, one_app_posix.cpp)
#pragma once
#include <memory>
#include <string>

namespace kp::desk {

class OneApp {
public:
  // name: the program's ("fpvdroid"; fpvdroid_sim is another). Where the one that runs is closing just now, this waits
  // for its end, which may take it a few seconds: a clip is being saved, the adapter let go of. ask: one that runs is to
  // show itself.
  explicit OneApp(const std::string &name, bool ask = true);
  ~OneApp();
  OneApp(const OneApp &) = delete;
  OneApp &operator=(const OneApp &) = delete;

  bool first() const { return _first; }  // false: another runs
  bool asked_to_show();                  // true once for each time that another was started (looked at now and then)
  void going();                          // this one is closing: another that is started is to wait

private:
  static constexpr int kWaitMs = 20000;  // (the closing one gives itself less than that: app_window.cpp)
  struct Impl;
  std::unique_ptr<Impl> _i;
  bool _first = false;
};

}  // namespace kp::desk
