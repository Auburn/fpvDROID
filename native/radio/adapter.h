// fpvDROID radio: the adapter as the Radio uses it, whichever chip it has. The calls, the settings and the banks are
// wifi-sdr's Receiver's (receiver.h), which the radio was written for: 8192 samples a bank, a 64-bit word each, path A's
// 12-bit I and Q in its bits 0-23 and path B's in 24-47 (bank_paths.h). Another chip's driver gives its samples that form.
#pragma once
#include <functional>
#include <memory>
#include <string>

#include "gain_control.h"
#include "receiver.h"
#include "session.h"
#include "spectrum.h"

namespace kp {

class Adapter {
public:
  // What the radio has to know of the chip beside wsdr::RxCaps.
  struct Traits {
    double scan_db = GainControl::kScan;  // the gain of a scan and a sweep
    bool limits_softly = true;            // GainControl::set_adapter: holds
    bool dc_repairable = true;            // its DC filter is one Blind spot repair can undo (dsp/dc_restore.h)
    Passband passband = Passband::Rtl8812bu;
    bool folds = false;                   // a strong VTX outside its span shows inside (fold_check.h)
  };
  virtual ~Adapter() = default;
  virtual Traits traits() const { return {}; }
  // As wsdr::Receiver's of the same names.
  virtual void open(const wsdr::RxSettings &s, int bus, const std::string &port, int fd) = 0;
  virtual void close() = 0;
  virtual void need_continuous(double) {}
  virtual wsdr::RxCaps caps() const = 0;
  virtual void start(wsdr::BankSink sink) = 0;
  virtual void stop() = 0;
  virtual void set(const wsdr::RxSettings &s) = 0;
  virtual wsdr::RxSettings settings() const = 0;
  virtual wsdr::RxStatus status() const = 0;
};

// The adapter behind a usbfs fd (< 0: on the bus), if it is of the kind this finds; else null.
using FindAdapter = std::function<std::unique_ptr<Adapter>(int fd)>;

// An RTL8812BU: wifi-sdr's Receiver as it is.
class RealtekAdapter : public Adapter {
public:
  explicit RealtekAdapter(Logger_t log) : _rx(std::move(log)) {}
  void open(const wsdr::RxSettings &s, int bus, const std::string &port, int fd) override {
    _rx.open(wsdr::kPid8812bu, s, bus, port, fd);
  }
  void close() override { _rx.close(); }
  void need_continuous(double fs) override { _rx.need_continuous(fs); }
  wsdr::RxCaps caps() const override { return _rx.caps(); }
  void start(wsdr::BankSink sink) override { _rx.start(std::move(sink)); }
  void stop() override { _rx.stop(); }
  void set(const wsdr::RxSettings &s) override { _rx.set(s); }
  wsdr::RxSettings settings() const override { return _rx.settings(); }
  wsdr::RxStatus status() const override { return _rx.status(); }

private:
  wsdr::Receiver _rx;
};

}  // namespace kp
