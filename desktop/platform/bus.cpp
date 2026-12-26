// The adapters on the USB bus: listed, and watched for coming and going. libusb on every system; whether each can be
// opened is the system's own to say (find_access).
#include "platform/bus.h"

#include <libusb.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>

#include "platform/adapter_ids.h"

namespace kp::desk {

namespace {

// One libusb context for the list and the watch, as long as the process lives: making one goes through the whole bus
// each time (on Windows, every hub of it). libusb keeps the list of an open one up to date by itself. Never closed:
// the watch may be in it as the process ends. Null: no libusb here, or not now (asked again at the next call).
libusb_context *context() {
  static std::atomic<libusb_context *> made{nullptr};
  libusb_context *c = made;
  if (c) return c;
  if (const int rc = libusb_init_context(&c, nullptr, 0)) {
    std::fprintf(stderr, "usb: libusb does not start: %s\n", libusb_error_name(rc));
    return nullptr;
  }
  libusb_context *first = nullptr;
  if (!made.compare_exchange_strong(first, c)) {
    libusb_exit(c);
    return first;
  }
  return c;
}

std::string port_path(libusb_device *d) {
  uint8_t ports[8];
  const int n = libusb_get_port_numbers(d, ports, sizeof ports);
  std::string s;
  for (int i = 0; i < n; i++) s += (i ? "." : "") + std::to_string(ports[i]);
  return s;
}

class Watch : public BusWatch {
public:
  Watch(libusb_context *ctx, std::function<void()> changed) : _ctx(ctx), _changed(std::move(changed)) {}
  bool start() {
    const int rc = libusb_hotplug_register_callback(
        _ctx, LIBUSB_HOTPLUG_EVENT_DEVICE_ARRIVED | LIBUSB_HOTPLUG_EVENT_DEVICE_LEFT, 0, LIBUSB_HOTPLUG_MATCH_ANY,
        LIBUSB_HOTPLUG_MATCH_ANY, LIBUSB_HOTPLUG_MATCH_ANY, event, this, &_handle);
    if (rc != LIBUSB_SUCCESS) return false;
    _thread = std::thread([this] { run(); });
    return true;
  }
  ~Watch() override {
    _stop = true;
    if (!_thread.joinable()) return;
    libusb_hotplug_deregister_callback(_ctx, _handle);
    libusb_interrupt_event_handler(_ctx);
    _thread.join();
  }

private:
  using clock = std::chrono::steady_clock;

  static int LIBUSB_CALL event(libusb_context *, libusb_device *d, libusb_hotplug_event, void *self) {
    libusb_device_descriptor dd{};
    if (libusb_get_device_descriptor(d, &dd) == 0 && known_adapter(dd.idVendor, dd.idProduct))
      static_cast<Watch *>(self)->_seen = true;  // (libusb may not be asked anything from in here)
    return 0;
  }

  // An adapter is on the bus before it is ready: Windows binds its driver, udev gives the user his rights, and only
  // then can it be opened. So the word is given again at these times after an event.
  void run() {
    static constexpr std::chrono::milliseconds kAgain[] = {
        std::chrono::milliseconds(300), std::chrono::milliseconds(1000), std::chrono::milliseconds(3000)};
    clock::time_point came;
    size_t said = std::size(kAgain);
    while (!_stop) {
      timeval tv{0, 200000};
      const int rc = libusb_handle_events_timeout_completed(_ctx, &tv, nullptr);
      if (_stop) break;
      if (rc != LIBUSB_SUCCESS && rc != LIBUSB_ERROR_INTERRUPTED && rc != LIBUSB_ERROR_TIMEOUT)
        std::this_thread::sleep_for(std::chrono::milliseconds(200));  // (never a busy loop over an error)
      if (_seen.exchange(false)) {
        came = clock::now();
        said = 0;
        _changed();
      } else if (said < std::size(kAgain) && clock::now() - came >= kAgain[said]) {
        said++;
        _changed();
      }
    }
  }

  libusb_context *_ctx;
  std::function<void()> _changed;
  libusb_hotplug_callback_handle _handle = 0;
  std::atomic<bool> _stop{false}, _seen{false};
  std::thread _thread;
};

}  // namespace

#if defined(__APPLE__)
void find_access(std::vector<Adapter> &) {}  // nothing is to be set up: whoever is logged in may open it
std::string who_has(const Adapter &) { return {}; }  // (IOKit's UsbExclusiveOwner may tell: nobody has tried it on a Mac)
#endif

std::vector<Adapter> list_adapters() {
  std::vector<Adapter> out;
  libusb_context *ctx = context();
  if (!ctx) return out;
  libusb_device **list = nullptr;
  const ssize_t n = libusb_get_device_list(ctx, &list);
  for (ssize_t i = 0; i < n; i++) {
    libusb_device_descriptor dd{};
    if (libusb_get_device_descriptor(list[i], &dd) != 0 || !known_adapter(dd.idVendor, dd.idProduct)) continue;
    Adapter a;
    a.bus = libusb_get_bus_number(list[i]);
    a.port = port_path(list[i]);
    a.vid = dd.idVendor;
    a.pid = dd.idProduct;
    a.speed = libusb_get_device_speed(list[i]);
    out.push_back(std::move(a));
  }
  if (n >= 0) libusb_free_device_list(list, 1);
  if (!out.empty()) find_access(out);
  return out;
}

std::unique_ptr<BusWatch> watch_bus(std::function<void()> changed) {
  libusb_context *ctx = context();
  if (!ctx || !libusb_has_capability(LIBUSB_CAP_HAS_HOTPLUG)) return nullptr;
  auto w = std::make_unique<Watch>(ctx, std::move(changed));
  return w->start() ? std::move(w) : nullptr;
}

}  // namespace kp::desk
