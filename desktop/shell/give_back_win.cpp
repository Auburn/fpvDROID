#include "shell/give_back.h"

#include <windows.h>

#include <commctrl.h>

#include <algorithm>
#include <atomic>
#include <thread>

#include "app/status_words.h"
#include "app/text.h"
#include "app/versions.h"
#include "driver/devices.h"
#include "log.h"

namespace kp::desk {

namespace {

// One box, which goes from the question to what came of it. The work is done beside it, on a thread of its own: Windows'
// question belongs to this box, so that it comes up over it and not down in the task bar (platform/adapters_win.cpp).
class Box {
public:
  using Shown = std::function<void(void *, const std::string &)>;
  Box(const SystemPorts &system, OneApp &app, OneApp &me, const Shown &shown)
      : _system(system), _app(app), _me(me), _shown(shown) {}
  ~Box() {
    if (_work.joinable()) _work.join();
  }

  int run() {
    const std::vector<Adapter> all = _app.first() ? _system.list_adapters() : std::vector<Adapter>();
    _plugged_in = !all.empty();
    if (!_app.first()) {
      tell(tr(Txt::give_back_app_open), false);
    } else if (_system.set_up_there() || std::any_of(all.begin(), all.end(), [](const Adapter &a) {
                 return a.access == Adapter::Access::Ok;  // (by another program's driver, then)
               })) {
      ask();
    } else {
      tell(tr(Txt::give_back_nothing), false);
    }
    const HRESULT r = TaskDialogIndirect(&_page, nullptr, nullptr, nullptr);
    return FAILED(r) || _failed;
  }

private:
  enum class At { Asks, Works, Told };
  static constexpr int kGive = 100;

  // The page there is to be: the box takes it from _page as it opens, or in go().
  void page(At at, const std::string &title, const std::string &words) {
    _at = at;
    _says = words;
    _title = driver::wide(title);
    _words = driver::wide(words);
    _page = {};
    _page.cbSize = sizeof _page;
    _page.hInstance = GetModuleHandleW(nullptr);
    _page.dwFlags = TDF_CALLBACK_TIMER | TDF_SIZE_TO_CONTENT;
    _page.pszWindowTitle = L"fpvDROID";
    _page.pszMainInstruction = title.empty() ? nullptr : _title.c_str();
    _page.pszContent = _words.c_str();
    _page.pfCallback = [](HWND w, UINT what, WPARAM wp, LPARAM, LONG_PTR me) {
      return reinterpret_cast<Box *>(me)->happened(w, what, wp);
    };
    _page.lpCallbackData = reinterpret_cast<LONG_PTR>(this);
  }
  void ask() {
    page(At::Asks, tr(Txt::give_back_confirm_title), tr(Txt::give_back_driver_confirm));
    _give = driver::wide(tr(Txt::give_back_button));
    _button = {kGive, _give.c_str()};
    _page.pButtons = &_button;
    _page.cButtons = 1;
    _page.nDefaultButton = kGive;
    _page.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    _page.dwFlags |= TDF_ALLOW_DIALOG_CANCELLATION;
  }
  void work() {
    page(At::Works, tr(Txt::give_back_busy), tr(Txt::status_setting_up_detail));
    _page.dwFlags |= TDF_SHOW_MARQUEE_PROGRESS_BAR;
    _page.dwCommonButtons = TDCBF_CANCEL_BUTTON;  // (dead: what has begun is not left half way)
    _done = false;
    _work = std::thread([this] {
      _back = _system.give_adapter_back(nullptr);
      if (!_system.list_adapters().empty()) _plugged_in = true;  // (it may have come meanwhile)
      _done = true;
    });
  }
  void tell(const std::string &words, bool again) {
    page(At::Told, "", words);
    _page.pszMainIcon = _failed ? TD_WARNING_ICON : TD_INFORMATION_ICON;
    _page.dwCommonButtons = TDCBF_CLOSE_BUTTON | (again ? TDCBF_RETRY_BUTTON : 0);
    _page.dwFlags |= TDF_ALLOW_DIALOG_CANCELLATION;
  }
  void go(HWND w) { SendMessageW(w, TDM_NAVIGATE_PAGE, 0, reinterpret_cast<LPARAM>(&_page)); }

  // S_FALSE: the button pressed does not close the box.
  HRESULT happened(HWND w, UINT what, WPARAM button) {
    if (what == TDN_CREATED || what == TDN_NAVIGATED) {
      if (_at == At::Asks) SendMessageW(w, TDM_SET_BUTTON_ELEVATION_REQUIRED_STATE, kGive, TRUE);  // Windows' shield
      if (_at == At::Works) {
        SendMessageW(w, TDM_SET_PROGRESS_BAR_MARQUEE, TRUE, 0);
        SendMessageW(w, TDM_ENABLE_BUTTON, IDCANCEL, FALSE);
      }
      if (_shown) _shown(w, _says);
    } else if (what == TDN_BUTTON_CLICKED) {
      if (_at == At::Works) return S_FALSE;
      if (button != kGive && button != IDRETRY) return S_OK;
      _failed = false;
      work();
      go(w);
      return S_FALSE;
    } else if (what == TDN_TIMER && _at == At::Works && _done) {
      _work.join();
      _failed = !_back.failed.empty();
      KP_LOGI("fpvDROID %s %s: giving back: %s%s%s", app_version().c_str(), app_commit().c_str(),
              _failed ? _back.failed.c_str() : "done", _back.restart ? ", but for a restart" : "",
              _back.others ? ", another program's driver is left" : "");
      tell(given_back_words(_back, _plugged_in), _failed);
      go(w);
    }
    // (this was started once more, or fpvDROID was, which this is in the way of)
    if (what == TDN_TIMER && (_me.asked_to_show() || _app.asked_to_show())) SetForegroundWindow(w);
    return S_OK;
  }

  const SystemPorts &_system;
  OneApp &_app, &_me;
  const Shown &_shown;
  bool _plugged_in = false, _failed = false;
  At _at = At::Asks;
  std::string _says;
  std::wstring _title, _words, _give;
  TASKDIALOG_BUTTON _button{};
  TASKDIALOGCONFIG _page{};
  std::thread _work;
  std::atomic<bool> _done = false;
  GivenBack _back;
};

}  // namespace

int give_back_alone(const SystemPorts &system, OneApp &app, OneApp &box,
                    const std::function<void(void *window, const std::string &words)> &shown) {
  return Box(system, app, box, shown).run();
}

}  // namespace kp::desk
