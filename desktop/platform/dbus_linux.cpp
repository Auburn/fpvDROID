#include "platform/dbus_linux.h"

#include <dlfcn.h>

namespace kp::desk {

namespace {

struct Connection;
struct Message;
// libdbus's DBusError is 32 bytes on 64-bit systems: two texts, some bits, one pointer to spare
struct Error {
  alignas(8) char room[64];
};

struct Library {
  void (*error_init)(Error *) = nullptr;
  void (*error_free)(Error *) = nullptr;
  int (*threads_init_default)() = nullptr;
  Connection *(*bus_get_private)(int, Error *) = nullptr;
  void (*set_exit_on_disconnect)(Connection *, uint32_t) = nullptr;
  void (*connection_close)(Connection *) = nullptr;
  void (*connection_unref)(Connection *) = nullptr;
  Message *(*new_method_call)(const char *, const char *, const char *, const char *) = nullptr;
  uint32_t (*append_args)(Message *, int, ...) = nullptr;
  Message *(*send_with_reply_and_block)(Connection *, Message *, int, Error *) = nullptr;
  void (*message_unref)(Message *) = nullptr;
  bool there = false;

  Library() {
    void *h = dlopen("libdbus-1.so.3", RTLD_NOW | RTLD_LOCAL);
    if (!h) return;
    const auto take = [&](auto &f, const char *name) {
      f = reinterpret_cast<std::remove_reference_t<decltype(f)>>(dlsym(h, name));
      return f != nullptr;
    };
    there = take(error_init, "dbus_error_init") && take(error_free, "dbus_error_free") &&
            take(threads_init_default, "dbus_threads_init_default") && take(bus_get_private, "dbus_bus_get_private") &&
            take(set_exit_on_disconnect, "dbus_connection_set_exit_on_disconnect") &&
            take(connection_close, "dbus_connection_close") && take(connection_unref, "dbus_connection_unref") &&
            take(new_method_call, "dbus_message_new_method_call") && take(append_args, "dbus_message_append_args") &&
            take(send_with_reply_and_block, "dbus_connection_send_with_reply_and_block") &&
            take(message_unref, "dbus_message_unref") && threads_init_default();
  }
};

const Library &library() {
  static const Library l;
  return l;
}

class Bus : public DBus {
public:
  explicit Bus(Connection *c) : _c(c) {}
  ~Bus() override {
    library().connection_close(_c);
    library().connection_unref(_c);
  }
  bool call(const char *to, const char *path, const char *interface, const char *method,
            const std::vector<Value> &args) override {
    const Library &l = library();
    Message *m = l.new_method_call(to, path, interface, method);
    if (!m) return false;
    bool ok = true;
    for (const Value &a : args) {
      if (const auto *i = std::get_if<int32_t>(&a)) ok = ok && l.append_args(m, 'i', i, 0);
      else ok = ok && l.append_args(m, 't', &std::get<uint64_t>(a), 0);
    }
    Error e;
    l.error_init(&e);
    Message *r = ok ? l.send_with_reply_and_block(_c, m, 1500, &e) : nullptr;
    l.message_unref(m);
    if (r) l.message_unref(r);
    l.error_free(&e);
    return r != nullptr;
  }

private:
  Connection *_c;
};

}  // namespace

std::unique_ptr<DBus> DBus::open() {
  const Library &l = library();
  if (!l.there) return nullptr;
  Error e;
  l.error_init(&e);
  Connection *c = l.bus_get_private(1 /* DBUS_BUS_SYSTEM */, &e);
  l.error_free(&e);
  if (!c) return nullptr;
  l.set_exit_on_disconnect(c, 0);  // (libdbus ends the process with the desktop's session otherwise)
  return std::make_unique<Bus>(c);
}

}  // namespace kp::desk
