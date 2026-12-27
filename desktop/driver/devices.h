// fpvDROID desktop, Windows: the adapters as Plug and Play has them, read without opening one: which driver each has,
// which drivers Windows could give it, and whether the PC is on a network through it. No rights are needed for any of
// it.
#pragma once
#include <string>
#include <vector>

#include <windows.h>

#include <cfgmgr32.h>

#include "platform/adapter_ids.h"

namespace kp::desk::driver {

std::string utf8(const std::wstring &s);
std::wstring wide(const std::string &s);
std::string system_error(DWORD code);  // Windows' own words for it, and the number: "Access is denied (5)"

struct Device {
  DEVINST node = 0;
  std::wstring id;  // its instance: USB\VID_0BDA&PID_B812\123456
  int vid = 0, pid = 0;
  bool present = false;  // plugged in; else only Windows' record of one that was
  int bus = 0;           // as libusb numbers them, 0: not found
  std::string port;      // "1.4", as libusb has it (Adapter::port); "" where Windows does not say
  std::string service;   // the driver bound to it: "WINUSB", "RtlWlanU"; "": none
  std::string name;      // as the Device Manager shows it
  std::string inf;       // the package it comes from: "oem12.inf"
  std::string provider;  // ... and whose that is
  ULONG problem = 0;     // the Device Manager's code (28: no driver)
  bool winusb() const { return _stricmp(service.c_str(), "WINUSB") == 0; }
};

// The devices with this USB id. records: those that are not plugged in too.
std::vector<Device> devices(const AdapterId &id, bool records);
std::vector<Device> adapters(bool records);  // ... with any of kAdapterIds

// Its name in the kernel, which is that of every file open on it: "\Device\USBPDO-7".
std::wstring object_name(const Device &d);

// Whether the PC is connected to a network through this device just now.
bool carries_network(const Device &d);

// A driver Windows could give a device.
struct Candidate {
  std::string inf;  // "netrtwlanu.inf"
  std::string provider;
  std::wstring cls;  // its setup class: L"Net", L"USBDevice"
  DWORD rank = 0;    // 0xSSGGTHHH: signature, feature score, how the id fits. The lowest wins
};
// Those in Windows' store, or (inf: a path) that one INF's, best first.
std::vector<Candidate> candidates(const Device &d, const std::wstring &inf = {});

// The packages in Windows' store that came from an INF of that name, as they are called there ("oem12.inf").
struct Package {
  std::wstring published;
  std::string version;  // DriverVer: "12/01/2026,1.0.0.0"
};
std::vector<Package> packages(const std::wstring &original_name);
std::string inf_version(const std::wstring &path);  // an INF file's DriverVer, "" if it cannot be read

}  // namespace kp::desk::driver
