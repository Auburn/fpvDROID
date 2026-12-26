#include <winsock2.h>  // (before windows.h, which else brings in the old one)

#include "driver/devices.h"

#include <ws2ipdef.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <setupapi.h>

#include <initguid.h>
#include <devpkey.h>
#include <usbiodef.h>

#include <algorithm>
#include <memory>

namespace kp::desk::driver {

std::string utf8(const std::wstring &s) {
  const int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
  std::string out(n, 0);
  WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n, nullptr, nullptr);
  return out;
}

std::wstring wide(const std::string &s) {
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring out(n, 0);
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
  return out;
}

std::string system_error(DWORD code) {
  // (Plug and Play's own errors, 0xE000...., have their words under another number)
  const DWORD known = (code & 0xe0000000) == 0xe0000000 ? static_cast<DWORD>(HRESULT_FROM_SETUPAPI(code)) : code;
  wchar_t text[400] = L"";
  DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, known, 0, text,
                           ARRAYSIZE(text), nullptr);
  while (n && (text[n - 1] <= L' ' || text[n - 1] == L'.')) text[--n] = 0;
  char number[24];
  std::snprintf(number, sizeof number, code > 0xffff ? "0x%08lX" : "%lu", code);
  return n ? utf8(text) + " (" + number + ")" : std::string("error ") + number;
}

namespace {

std::wstring property(DEVINST node, const DEVPROPKEY &key) {
  DEVPROPTYPE type = 0;
  ULONG bytes = 0;
  if (CM_Get_DevNode_PropertyW(node, &key, &type, nullptr, &bytes, 0) != CR_BUFFER_SMALL) return {};
  if (type != DEVPROP_TYPE_STRING && type != DEVPROP_TYPE_STRING_LIST) return {};
  std::wstring s(bytes / sizeof(wchar_t) + 1, 0);
  if (CM_Get_DevNode_PropertyW(node, &key, &type, reinterpret_cast<PBYTE>(s.data()), &bytes, 0) != CR_SUCCESS)
    return {};
  return s.c_str();  // (of a list, the first)
}

// "PCIROOT(0)#PCI(0801)#USBROOT(0)#USB(1)#USB(4)" -> "1.4"
std::string port_of(const std::wstring &location) {
  std::string port;
  for (size_t at = 0; (at = location.find(L"#USB(", at)) != std::wstring::npos; at += 5) {
    const int n = _wtoi(location.c_str() + at + 5);
    if (n > 0) port += (port.empty() ? "" : ".") + std::to_string(n);
  }
  return port;
}

struct InfoSet {
  HDEVINFO h;
  explicit InfoSet(HDEVINFO set) : h(set) {}
  ~InfoSet() {
    if (h != INVALID_HANDLE_VALUE) SetupDiDestroyDeviceInfoList(h);
  }
  InfoSet(const InfoSet &) = delete;
  InfoSet &operator=(const InfoSet &) = delete;
};

bool is_root_hub(const std::wstring &id) { return id.find(L"\\ROOT_HUB") != std::wstring::npos; }

// The PC's USB root hubs in the order libusb finds them in, which is what its bus numbers are: the first is bus 1
// (winusb_get_device_list in its windows_winusb.c, whose calls these are).
std::vector<DEVINST> root_hubs() {
  std::vector<DEVINST> hubs;
  const InfoSet set(
      SetupDiGetClassDevsA(nullptr, nullptr, nullptr, DIGCF_ALLCLASSES | DIGCF_PRESENT | DIGCF_DEVICEINTERFACE));
  if (set.h == INVALID_HANDLE_VALUE) return hubs;
  SP_DEVICE_INTERFACE_DATA face{};
  face.cbSize = sizeof face;
  for (DWORD i = 0; SetupDiEnumDeviceInterfaces(set.h, nullptr, &GUID_DEVINTERFACE_USB_HUB, i, &face); i++) {
    SP_DEVINFO_DATA dev{};
    dev.cbSize = sizeof dev;
    SetupDiGetDeviceInterfaceDetailW(set.h, &face, nullptr, 0, nullptr, &dev);  // (fails for its path; fills dev)
    wchar_t id[MAX_DEVICE_ID_LEN];
    if (dev.DevInst && CM_Get_Device_IDW(dev.DevInst, id, ARRAYSIZE(id), 0) == CR_SUCCESS && is_root_hub(id))
      hubs.push_back(dev.DevInst);
  }
  return hubs;
}

int bus_of(DEVINST node, const std::vector<DEVINST> &hubs) {
  for (int up = 0; up < 12; up++) {  // (USB nests 7 deep)
    const auto it = std::find(hubs.begin(), hubs.end(), node);
    if (it != hubs.end()) return static_cast<int>(it - hubs.begin()) + 1;
    if (CM_Get_Parent(&node, node, 0) != CR_SUCCESS) break;
  }
  return 0;
}

std::wstring file_name(const std::wstring &path) { return path.substr(path.find_last_of(L"\\/") + 1); }

}  // namespace

std::vector<Device> devices(const AdapterId &of, bool records) {
  std::vector<Device> out;
  wchar_t filter[40];
  swprintf_s(filter, L"USB\\VID_%04X&PID_%04X", of.vid, of.pid);
  const ULONG flags = CM_GETIDLIST_FILTER_ENUMERATOR | (records ? 0 : CM_GETIDLIST_FILTER_PRESENT);
  std::vector<wchar_t> list;
  CONFIGRET rc = CR_BUFFER_SMALL;
  for (int tries = 0; rc == CR_BUFFER_SMALL && tries < 5; tries++) {  // (one may be plugged in between the two calls)
    ULONG chars = 0;
    if (CM_Get_Device_ID_List_SizeW(&chars, filter, flags) != CR_SUCCESS) return out;
    list.assign(chars + 2, 0);
    rc = CM_Get_Device_ID_ListW(filter, list.data(), static_cast<ULONG>(list.size()), flags);
  }
  if (rc != CR_SUCCESS) return out;
  std::vector<DEVINST> hubs;
  for (const wchar_t *id = list.data(); *id; id += wcslen(id) + 1) {
    Device d;
    d.id = id;
    d.vid = of.vid;
    d.pid = of.pid;
    std::wstring name = d.id;
    d.present = CM_Locate_DevNodeW(&d.node, name.data(), CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS;
    if (!d.present && CM_Locate_DevNodeW(&d.node, name.data(), CM_LOCATE_DEVNODE_PHANTOM) != CR_SUCCESS) continue;
    if (d.present) {
      ULONG status = 0;
      if (CM_Get_DevNode_Status(&status, &d.problem, d.node, 0) != CR_SUCCESS || !(status & DN_HAS_PROBLEM))
        d.problem = 0;
      if (hubs.empty()) hubs = root_hubs();
      d.bus = bus_of(d.node, hubs);
      d.port = port_of(property(d.node, DEVPKEY_Device_LocationPaths));
    }
    d.service = utf8(property(d.node, DEVPKEY_Device_Service));
    d.name = utf8(property(d.node, DEVPKEY_Device_FriendlyName));
    if (d.name.empty()) d.name = utf8(property(d.node, DEVPKEY_Device_DeviceDesc));
    d.inf = utf8(property(d.node, DEVPKEY_Device_DriverInfPath));
    d.provider = utf8(property(d.node, DEVPKEY_Device_DriverProvider));
    out.push_back(std::move(d));
  }
  return out;
}

std::vector<Device> adapters(bool records) {
  std::vector<Device> all;
  for (const AdapterId &id : kAdapterIds)
    for (Device &d : devices(id, records)) all.push_back(std::move(d));
  return all;
}

std::wstring object_name(const Device &d) { return property(d.node, DEVPKEY_Device_PDOName); }

bool carries_network(const Device &d) {
  if (!d.present) return false;
  HKEY key = nullptr;
  if (CM_Open_DevNode_Key(d.node, KEY_READ, 0, RegDisposition_OpenExisting, &key, CM_REGISTRY_SOFTWARE) != CR_SUCCESS)
    return false;
  wchar_t text[64] = L"";
  DWORD bytes = sizeof text;
  const LSTATUS rc = RegGetValueW(key, nullptr, L"NetCfgInstanceId", RRF_RT_REG_SZ, nullptr, text, &bytes);
  RegCloseKey(key);
  GUID guid;
  MIB_IF_ROW2 row{};
  if (rc != ERROR_SUCCESS || CLSIDFromString(text, &guid) != NOERROR ||
      ConvertInterfaceGuidToLuid(&guid, &row.InterfaceLuid) != NO_ERROR || GetIfEntry2(&row) != NO_ERROR)
    return false;
  return row.OperStatus == IfOperStatusUp;  // (a Wi-Fi adapter's is up only while it is connected)
}

std::vector<Candidate> candidates(const Device &d, const std::wstring &inf) {
  std::vector<Candidate> out;
  const InfoSet set(SetupDiCreateDeviceInfoList(nullptr, nullptr));
  SP_DEVINFO_DATA dev{};
  dev.cbSize = sizeof dev;
  if (set.h == INVALID_HANDLE_VALUE || !SetupDiOpenDeviceInfoW(set.h, d.id.c_str(), nullptr, 0, &dev)) return out;
  SP_DEVINSTALL_PARAMS_W how{};
  how.cbSize = sizeof how;
  if (!SetupDiGetDeviceInstallParamsW(set.h, &dev, &how)) return out;
  how.FlagsEx |= DI_FLAGSEX_ALLOWEXCLUDEDDRVS;
  if (!inf.empty()) {
    how.Flags |= DI_ENUMSINGLEINF;
    if (wcscpy_s(how.DriverPath, inf.c_str())) return out;
  }
  if (!SetupDiSetDeviceInstallParamsW(set.h, &dev, &how) ||
      !SetupDiBuildDriverInfoList(set.h, &dev, SPDIT_COMPATDRIVER))
    return out;
  SP_DRVINFO_DATA_W drv{};
  drv.cbSize = sizeof drv;
  for (DWORD i = 0; SetupDiEnumDriverInfoW(set.h, &dev, SPDIT_COMPATDRIVER, i, &drv); i++) {
    SP_DRVINSTALL_PARAMS params{};
    params.cbSize = sizeof params;
    std::vector<uint8_t> room(sizeof(SP_DRVINFO_DETAIL_DATA_W) + 4096);
    auto *detail = reinterpret_cast<SP_DRVINFO_DETAIL_DATA_W *>(room.data());
    detail->cbSize = sizeof *detail;
    if (!SetupDiGetDriverInstallParamsW(set.h, &dev, &drv, &params) ||
        !SetupDiGetDriverInfoDetailW(set.h, &dev, &drv, detail, static_cast<DWORD>(room.size()), nullptr))
      continue;
    Candidate c;
    c.inf = utf8(file_name(detail->InfFileName));
    c.provider = utf8(drv.ProviderName);
    c.rank = params.Rank;
    GUID guid;
    wchar_t cls[MAX_CLASS_NAME_LEN] = L"";
    if (SetupDiGetINFClassW(detail->InfFileName, &guid, cls, ARRAYSIZE(cls), nullptr)) c.cls = cls;
    out.push_back(std::move(c));
  }
  std::stable_sort(out.begin(), out.end(), [](const Candidate &a, const Candidate &b) { return a.rank < b.rank; });
  SetupDiDestroyDriverInfoList(set.h, &dev, SPDIT_COMPATDRIVER);
  return out;
}

std::string inf_version(const std::wstring &path) {
  const HINF inf = SetupOpenInfFileW(path.c_str(), nullptr, INF_STYLE_WIN4, nullptr);
  if (inf == INVALID_HANDLE_VALUE) return {};
  std::string version;
  INFCONTEXT line;
  wchar_t date[32] = L"", number[32] = L"";
  if (SetupFindFirstLineW(inf, L"Version", L"DriverVer", &line) &&
      SetupGetStringFieldW(&line, 1, date, ARRAYSIZE(date), nullptr) &&
      SetupGetStringFieldW(&line, 2, number, ARRAYSIZE(number), nullptr))
    version = utf8(date) + "," + utf8(number);
  SetupCloseInfFile(inf);
  return version;
}

std::vector<Package> packages(const std::wstring &original_name) {
  std::vector<Package> out;
  wchar_t windows[MAX_PATH];
  if (!GetSystemWindowsDirectoryW(windows, ARRAYSIZE(windows))) return out;
  const std::wstring folder = std::wstring(windows) + L"\\INF\\";
  WIN32_FIND_DATAW found;
  const HANDLE h = FindFirstFileW((folder + L"oem*.inf").c_str(), &found);
  if (h == INVALID_HANDLE_VALUE) return out;
  do {
    const std::wstring path = folder + found.cFileName;
    // (the size first: of the two structures' lengths only the first is fixed)
    DWORD bytes = 0;
    SetupGetInfInformationW(path.c_str(), INFINFO_INF_NAME_IS_ABSOLUTE, nullptr, 0, &bytes);
    if (!bytes) continue;
    std::vector<uint8_t> room(bytes);
    auto *info = reinterpret_cast<SP_INF_INFORMATION *>(room.data());
    SP_ORIGINAL_FILE_INFO_W was{};
    was.cbSize = sizeof was;
    if (SetupGetInfInformationW(path.c_str(), INFINFO_INF_NAME_IS_ABSOLUTE, info, bytes, nullptr) &&
        SetupQueryInfOriginalFileInformationW(info, 0, nullptr, &was) &&
        _wcsicmp(was.OriginalInfName, original_name.c_str()) == 0)
      out.push_back({found.cFileName, inf_version(path)});
  } while (FindNextFileW(h, &found));
  FindClose(h);
  return out;
}

}  // namespace kp::desk::driver
