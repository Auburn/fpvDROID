#include "driver/install.h"

#include <bcrypt.h>
#include <newdev.h>
#include <sddl.h>
#include <setupapi.h>

#include <cstdio>

namespace kp::desk::driver {

Request parse(int argc, const wchar_t *const *argv) {
  Request r;
  for (int i = 1; i < argc; i++) {
    const std::wstring a = argv[i];
    if (a == L"--pipe" && i + 1 < argc)
      r.pipe = argv[++i];
    else if (r.command == Command::Help && a == L"status")
      r.command = Command::Status;
    else if (r.command == Command::Help && a == L"install")
      r.command = Command::Install;
    else if (r.command == Command::Help && a == L"remove")
      r.command = Command::Remove;
    else
      return {};
  }
  return r;
}

std::string line_of(const Device &d) {
  char ids[16];
  std::snprintf(ids, sizeof ids, "%04x:%04x", d.vid, d.pid);
  std::string s = ids;
  s += !d.present ? " (not plugged in)" : d.port.empty() ? "" : " on port " + d.port;
  s += ": " + (d.service.empty() ? "no driver" : d.service);
  if (!d.inf.empty()) s += " (" + d.inf + ", " + d.provider + ")";
  if (d.problem) s += ", Windows' problem code " + std::to_string(d.problem);
  return s;
}

std::string refusal(const std::vector<Device> &present) {
  for (const Device &d : present)
    if (carries_network(d))
      return "this PC is on a network through the adapter (" + d.name + "). Disconnect it from the Wi-Fi first";
  return {};
}

namespace {

std::string lines_of(const std::vector<Device> &all) {
  std::string s;
  for (const Device &d : all) s += (s.empty() ? "" : "\n") + line_of(d);
  return s;
}

bool as_wanted(const Device &d, bool winusb) { return !d.problem && d.winusb() == winusb && !d.service.empty(); }

}  // namespace

Outcome ended(const std::vector<Device> &present, bool winusb, bool restart) {
  if (!restart)
    for (const Device &d : present)
      if (!as_wanted(d, winusb))
        return {kFailed, (winusb ? "the adapter did not take it: " : "the adapter did not take its Wi-Fi driver: ") +
                             line_of(d)};
  const std::string words = !present.empty() ? lines_of(present)
                            : winusb         ? "The driver is in place for when an adapter is plugged in."
                                             : "The driver is gone.";
  if (restart) return {kRestartNeeded, words + "\nRestart the PC to finish."};
  return {kDone, words};
}

Outcome with_others(Outcome o, const std::set<std::string> &others) {
  if (o.code == kFailed || others.empty()) return o;
  for (const std::string &other : others)
    o.words += "\nAnother program's driver of the same kind is still on this PC (" + other +
               "): an adapter plugged into another port may get that.";
  if (o.code == kDone) o.code = kOthersLeft;  // (else the restart is what the user has to hear of first)
  return o;
}

namespace {

// ---- the certificate, trusted for as long as the installation takes ----

bool ours(PCCERT_CONTEXT c) {
  wchar_t name[128] = L"";
  CertGetNameStringW(c, CERT_NAME_ATTR_TYPE, 0, const_cast<char *>(szOID_COMMON_NAME), name, ARRAYSIZE(name));
  return wcscmp(name, kSignerName) == 0;
}

HCERTSTORE machine_store(const wchar_t *name) {
  return CertOpenStore(CERT_STORE_PROV_SYSTEM_W, 0, 0, CERT_SYSTEM_STORE_LOCAL_MACHINE | CERT_STORE_OPEN_EXISTING_FLAG,
                       name);
}

constexpr const wchar_t *kStores[] = {L"Root", L"TrustedPublisher"};

// Takes every certificate of this program's making out of the machine's stores: this run's, and one that a run which
// was cut off left there. False: one is still there.
bool distrust() {
  bool clean = true;
  for (const wchar_t *name : kStores) {
    const HCERTSTORE store = machine_store(name);
    if (!store) {
      clean &= GetLastError() == ERROR_FILE_NOT_FOUND;
      continue;
    }
    for (PCCERT_CONTEXT c = nullptr; (c = CertEnumCertificatesInStore(store, c));) {
      if (!ours(c)) continue;
      // (deleting frees the context it is given, which the enumeration still needs)
      clean &= CertDeleteCertificateFromStore(CertDuplicateCertificateContext(c)) != FALSE;
    }
    CertCloseStore(store, 0);
  }
  return clean;
}

class Trust {
public:
  explicit Trust(const Certificate &c) {
    for (const wchar_t *name : kStores) {
      const HCERTSTORE store = CertOpenStore(CERT_STORE_PROV_SYSTEM_W, 0, 0, CERT_SYSTEM_STORE_LOCAL_MACHINE, name);
      const BOOL ok =
          store && CertAddCertificateContextToStore(store, c.get(), CERT_STORE_ADD_REPLACE_EXISTING, nullptr);
      const DWORD error = GetLastError();
      if (store) CertCloseStore(store, 0);
      if (!ok) {
        distrust();
        fail("the driver's signature could not be made one this PC trusts", error);
      }
    }
  }
  ~Trust() {
    if (!distrust())
      std::fprintf(stderr, "a certificate named \"%s\" could not be taken out again: delete it in certlm.msc\n",
                   utf8(kSignerName).c_str());
  }
  Trust(const Trust &) = delete;
  Trust &operator=(const Trust &) = delete;
};

// ---- a folder that only administrators can write in: between the INF being written there and Windows having taken it,
// a program of the user's must not be able to change it ----
class Workshop {
public:
  Workshop() {
    wchar_t windows[MAX_PATH];
    if (!GetSystemWindowsDirectoryW(windows, ARRAYSIZE(windows))) fail("the Windows folder", GetLastError());
    ULONGLONG random = 0;
    if (const NTSTATUS rc =
            BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&random), sizeof random, BCRYPT_USE_SYSTEM_PREFERRED_RNG))
      throw DriverError("no random number to be had (" + std::to_string(rc) + ")");
    wchar_t name[40];
    swprintf_s(name, L"\\Temp\\fpvdroid-%016llx", random);
    path = std::wstring(windows) + name;
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, FALSE};
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)",
                                                              SDDL_REVISION_1, &sa.lpSecurityDescriptor, nullptr))
      fail("a folder for the driver", GetLastError());
    const BOOL ok = CreateDirectoryW(path.c_str(), &sa);
    const DWORD error = GetLastError();
    LocalFree(sa.lpSecurityDescriptor);
    if (!ok) fail("a folder for the driver", error);
  }
  ~Workshop() {
    for (const wchar_t *name : {kInfName, kCatalogName}) DeleteFileW((path + L"\\" + name).c_str());
    RemoveDirectoryW(path.c_str());
  }
  Workshop(const Workshop &) = delete;
  Workshop &operator=(const Workshop &) = delete;
  std::wstring path;
};

// ---- one device given another driver ----

struct DeviceSet {
  HDEVINFO h = SetupDiCreateDeviceInfoList(nullptr, nullptr);
  SP_DEVINFO_DATA dev{};
  bool open(const Device &d) {
    dev.cbSize = sizeof dev;
    return h != INVALID_HANDLE_VALUE && SetupDiOpenDeviceInfoW(h, d.id.c_str(), nullptr, 0, &dev);
  }
  ~DeviceSet() {
    if (h != INVALID_HANDLE_VALUE) SetupDiDestroyDeviceInfoList(h);
  }
};

// The best driver there is for it that `takes` says yes to. 0, or Windows' error.
DWORD give_driver(const Device &d, const std::function<bool(const std::wstring &cls)> &takes, bool *restart) {
  DeviceSet set;
  if (!set.open(d)) return GetLastError();
  SP_DEVINSTALL_PARAMS_W how{};
  how.cbSize = sizeof how;
  if (!SetupDiGetDeviceInstallParamsW(set.h, &set.dev, &how)) return GetLastError();
  how.FlagsEx |= DI_FLAGSEX_ALLOWEXCLUDEDDRVS;
  if (!SetupDiSetDeviceInstallParamsW(set.h, &set.dev, &how) ||
      !SetupDiBuildDriverInfoList(set.h, &set.dev, SPDIT_COMPATDRIVER))
    return GetLastError();
  SP_DRVINFO_DATA_W drv{}, best{};
  drv.cbSize = best.cbSize = sizeof drv;
  DWORD best_rank = MAXDWORD;
  for (DWORD i = 0; SetupDiEnumDriverInfoW(set.h, &set.dev, SPDIT_COMPATDRIVER, i, &drv); i++) {
    SP_DRVINSTALL_PARAMS params{};
    params.cbSize = sizeof params;
    SP_DRVINFO_DETAIL_DATA_W detail{};
    detail.cbSize = sizeof detail;
    // (its hardware ids do not fit in there: that is no failure)
    if (!SetupDiGetDriverInstallParamsW(set.h, &set.dev, &drv, &params) ||
        (!SetupDiGetDriverInfoDetailW(set.h, &set.dev, &drv, &detail, sizeof detail, nullptr) &&
         GetLastError() != ERROR_INSUFFICIENT_BUFFER))
      continue;
    GUID guid;
    wchar_t cls[MAX_CLASS_NAME_LEN] = L"";
    if (!SetupDiGetINFClassW(detail.InfFileName, &guid, cls, ARRAYSIZE(cls), nullptr)) continue;
    if (params.Rank < best_rank && takes(cls)) {
      best = drv;
      best_rank = params.Rank;
    }
  }
  if (best_rank == MAXDWORD) return ERROR_NO_COMPAT_DRIVERS;
  BOOL reboot = FALSE;
  if (!DiInstallDevice(nullptr, set.h, &set.dev, &best, 0, &reboot)) return GetLastError();
  *restart |= reboot != FALSE;
  return 0;
}

// Windows keeps the driver it once chose for an adapter with its record, and takes it again when the adapter comes
// back. The record gone, it chooses anew.
void forget(const Device &d) {
  DeviceSet set;
  if (set.open(d)) DiUninstallDevice(nullptr, set.h, &set.dev, 0, nullptr);
}

// The adapters as they are once Windows has started them again with their new driver.
std::vector<Device> settled(bool winusb) {
  std::vector<Device> now;
  for (int tenths = 0; tenths < 100; tenths++) {
    now = adapters(false);
    bool all = true;
    for (const Device &d : now) all &= as_wanted(d, winusb);
    if (all) break;
    Sleep(100);
  }
  return now;
}

}  // namespace

Outcome status(const Say &say) {
  const std::vector<Device> all = adapters(true);
  Outcome o;
  for (const Device &d : all) {
    say(line_of(d));
    if (!d.present) continue;
    if (!d.winusb()) o.code = kNotSetUp;
    for (const Candidate &c : candidates(d)) {
      char rank[16];
      std::snprintf(rank, sizeof rank, "%08lX", c.rank);
      say("    could have: " + c.inf + " (" + c.provider + "), rank " + rank);
    }
  }
  if (all.empty()) say("no adapter that fpvDROID knows is or was plugged into this PC");
  const std::vector<Package> put_in = packages(kInfName);
  for (const Package &p : put_in)
    say("fpvDROID's driver is in Windows' store: " + utf8(p.published) + ", " + p.version);
  if (put_in.empty()) say("fpvDROID's driver is not in Windows' store");
  o.words = lines_of(all);
  return o;
}

Outcome install(const std::string &inf_text, const Say &say) {
  say("Every adapter of the kinds fpvDROID knows (RTL8812BU) gets Microsoft's WinUSB driver on this PC, and is no "
      "Wi-Fi "
      "adapter any more until that is undone (fpvdroid_driver remove).");
  if (std::string why = refusal(adapters(false)); !why.empty()) return {kRefused, why};
  bool restart = false;
  try {
    distrust();
    const std::vector<Package> before = packages(kInfName);
    const Workshop shop;
    const Certificate certificate = make_package(shop.path, inf_text);
    const std::wstring inf = shop.path + L"\\" + kInfName;
    const std::string version = inf_version(inf);
    // Trusted while Windows takes the package in and gives it to the adapters, no longer: it keeps what it made of the
    // signature with the package, and does not look at it again for an adapter that is plugged in later.
    const Trust trust(certificate);
    SetupSetNonInteractiveMode(TRUE);  // (an error in place of a question)
    bool there = false;                // the same package from an earlier time: another would only lie beside it
    for (const Package &p : before) there |= p.version == version;
    if (!there) {
      BOOL reboot = FALSE;
      const BOOL ok = DiInstallDriverW(nullptr, inf.c_str(), 0, &reboot);
      const DWORD error = GetLastError();
      // (no adapter plugged in, or none that wanted it: it is in the store all the same)
      if (!ok && error != ERROR_NO_MORE_ITEMS && error != ERROR_NO_SUCH_DEVINST)
        fail("Windows did not take the driver", error);
      restart |= reboot != FALSE;
    }
    // Those Windows did not see to by itself; also one that has WinUSB from another program's package (Zadig's), which
    // it could lose to a Wi-Fi driver again
    const std::vector<Package> mine = packages(kInfName);
    for (const Device &d : adapters(true)) {
      bool has = false;
      for (const Package &p : mine) has |= _stricmp(utf8(p.published).c_str(), d.inf.c_str()) == 0;
      if (has && !d.problem) continue;
      if (!d.present) {
        forget(d);
        continue;
      }
      const auto usb = [](const std::wstring &cls) { return _wcsicmp(cls.c_str(), L"USBDevice") == 0; };
      if (const DWORD error = give_driver(d, usb, &restart)) fail("Windows did not give the adapter the driver", error);
    }
    for (const Package &p : packages(kInfName))  // older ones; one that is in use stays
      if (p.version != version) SetupUninstallOEMInfW(p.published.c_str(), 0, nullptr);
  } catch (const DriverError &e) {
    return {kFailed, e.what()};
  }
  return ended(settled(true), true, restart);
}

Outcome remove(const Say &say) {
  say("fpvDROID's driver is taken off this PC, and its adapters go back to Windows' own Wi-Fi driver.");
  bool restart = false;
  wchar_t windows[MAX_PATH];
  if (!GetSystemWindowsDirectoryW(windows, ARRAYSIZE(windows))) return {kFailed, system_error(GetLastError())};
  distrust();
  SetupSetNonInteractiveMode(TRUE);
  for (const Package &p : packages(kInfName)) {
    BOOL reboot = FALSE;
    const std::wstring path = std::wstring(windows) + L"\\INF\\" + p.published;
    if (!DiUninstallDriverW(nullptr, path.c_str(), 0, &reboot)) {
      const DWORD error = GetLastError();
      if (!SetupUninstallOEMInfW(p.published.c_str(), SUOI_FORCEDELETE, nullptr))
        return {kFailed, "Windows did not let go of the driver: " + system_error(error)};
    }
    restart |= reboot != FALSE;
  }
  // Another program's WinUSB (Zadig's) may be next in line for them: the Wi-Fi driver is asked for by name. That
  // package is not this program's to take off the PC, but it is to be known of.
  std::set<std::string> others;
  for (const Device &d : adapters(true)) {
    for (const Candidate &c : candidates(d))
      if (_wcsicmp(c.cls.c_str(), L"USBDevice") == 0) others.insert(c.inf + ", " + c.provider);
    if (d.present && (d.winusb() || d.service.empty())) {
      const auto net = [](const std::wstring &cls) { return _wcsicmp(cls.c_str(), L"Net") == 0; };
      const DWORD error = give_driver(d, net, &restart);
      if (error == ERROR_NO_COMPAT_DRIVERS)
        return {kFailed, "Windows has no Wi-Fi driver for the adapter here. Windows Update may bring one"};
      if (error) return {kFailed, "Windows did not give the adapter its Wi-Fi driver: " + system_error(error)};
    } else if (!d.present && d.winusb()) {
      forget(d);
    }
  }
  return with_others(ended(settled(false), false, restart), others);
}

}  // namespace kp::desk::driver
