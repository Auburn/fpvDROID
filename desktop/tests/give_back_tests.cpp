// The box of the Start menu's "Give the adapter back to Wi-Fi" (shell/give_back.h), its buttons pressed by the test. No
// adapter and no driver is touched: what it would do is the test's. It is on the screen for a few seconds, and so only runs
// where that is asked for:
//   FPVDROID_WINDOW_TESTS=1 desk_give_back_tests           (else it is skipped)
#ifndef _WIN32
int main() { return 77; }
#else

#include <windows.h>

#include <commctrl.h>
#undef NEAR  // (checks.h has one of its own)

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#include "app/text.h"
#include "checks.h"
#include "shell/give_back.h"

using namespace kp::desk;

namespace {

// The box shown, and at each of its pages the next of these buttons pressed (0: none, it goes on by itself). Returns
// what the pages said, and the exit code at the end.
struct Went {
  std::vector<std::string> said;
  int code = -1;
};
Went went(const SystemPorts &system, OneApp &app, std::vector<int> presses) {
  OneApp me("fpvdroid_give_back_tests_box");
  Went w;
  std::vector<std::thread> fingers;
  w.code = give_back_alone(system, app, me, [&](void *box, const std::string &words) {
    const size_t page = w.said.size();
    w.said.push_back(words);
    CHECK(page < presses.size());
    const int button = page < presses.size() ? presses[page] : IDCANCEL;
    if (button)
      fingers.emplace_back([=] {
        std::this_thread::sleep_for(std::chrono::milliseconds(700));
        SendMessageW(static_cast<HWND>(box), TDM_CLICK_BUTTON, static_cast<WPARAM>(button), 0);
      });
  });
  for (std::thread &f : fingers) f.join();
  return w;
}

SystemPorts none() {
  SystemPorts s;
  s.list_adapters = [] { return std::vector<Adapter>(); };
  s.set_up_there = [] { return true; };
  s.give_adapter_back = [](const Adapter *) {
    CHECK(!"given back unasked");
    return GivenBack{};
  };
  return s;
}

constexpr int kGive = 100;

void the_box() {
  OneApp one("fpvdroid_give_back_tests");
  CHECK(one.first());
  const std::string asks = tr(Txt::give_back_driver_confirm), works = tr(Txt::status_setting_up_detail);
  using Said = std::vector<std::string>;

  // No is no
  SystemPorts s = none();
  Went w = went(s, one, {IDCANCEL});
  SAME(w.said, Said{asks});
  SAME(w.code, 0);

  // Yes, which Windows is told No to at first
  int asked = 0;
  std::atomic<bool> under_way = false;
  s.give_adapter_back = [&](const Adapter *) {
    under_way = true;
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    under_way = false;
    return asked++ ? GivenBack{} : GivenBack{.failed = tr(Txt::setup_refused)};
  };
  // (closed while it works: it stays)
  w = went(s, one, {kGive, IDCANCEL, IDRETRY, 0, IDCLOSE});
  SAME(w.said, (Said{asks, works, tr(Txt::give_back_failed, {tr(Txt::setup_refused)}), works, tr(Txt::give_back_done_away)}));
  SAME(w.code, 0);
  SAME(asked, 2);
  CHECK(!under_way);

  // With one plugged in, and Zadig's driver there too
  s.set_up_there = [] { return false; };
  s.list_adapters = [] { return std::vector<Adapter>{{.bus = 1, .port = "1"}}; };
  s.give_adapter_back = [](const Adapter *) { return GivenBack{.others = true}; };
  w = went(s, one, {kGive, 0, IDCLOSE});
  SAME(w.said.back(), tr(Txt::give_back_done) + ". " + tr(Txt::give_back_others));

  // It did not work, and is left at that
  s.give_adapter_back = [](const Adapter *) { return GivenBack{.failed = "a reason"}; };
  w = went(s, one, {kGive, 0, IDCLOSE});
  SAME(w.code, 1);

  // Nothing to give back
  s = none();
  s.set_up_there = [] { return false; };
  s.list_adapters = [] { return std::vector<Adapter>{{.access = Adapter::Access::WrongDriver}}; };
  w = went(s, one, {IDCLOSE});
  SAME(w.said, Said{tr(Txt::give_back_nothing)});
}

// The app is open (another thread, as Windows' mutex counts by those)
void beside_the_app() {
  OneApp app("fpvdroid_give_back_tests");
  CHECK(app.first());
  std::thread([] {
    OneApp one("fpvdroid_give_back_tests", false);
    CHECK(!one.first());
    const Went w = went(none(), one, {IDCLOSE});
    SAME(w.said, std::vector<std::string>{tr(Txt::give_back_app_open)});
  }).join();
  CHECK(!app.asked_to_show());  // (its window would cover the box)
}

}  // namespace

int main() {
  if (!std::getenv("FPVDROID_WINDOW_TESTS")) {
    std::printf("give_back_tests: skipped, as it puts a box on the screen (FPVDROID_WINDOW_TESTS=1)\n");
    return 77;
  }
  the_box();
  beside_the_app();
  return done("give_back_tests");
}
#endif
