// kp_adapter_ids_tests: every adapter the app opens, as its USB filter lists them
// (android/app/src/main/res/xml/device_filter.xml), is one wifi-sdr's open takes as an RTL8812BU (`kUsbAliases` in
// session.h, which patches/wifi-sdr-0001-playrx-stream.patch adds to) (ctest: "adapter_ids"). One missing from the
// alias table is let in by the app and then refused by the radio as "not the requested adapter". The MT7921AU is not
// wifi-sdr's: radio/mt7921_adapter.cpp takes it, by its one ID.
#include <cstdio>
#include <fstream>
#include <regex>
#include <sstream>
#include <string>

#include "session.h"

int main() {
  std::ifstream f(FPVDROID_DEVICE_FILTER);
  if (!f) {
    std::printf("cannot read %s\n", FPVDROID_DEVICE_FILTER);
    return 1;
  }
  std::stringstream xml;
  xml << f.rdbuf();
  const std::string s = xml.str();
  const std::regex device(R"re(<usb-device\s+vendor-id="([^"]+)"\s+product-id="([^"]+)")re");
  int listed = 0, refused = 0;
  for (std::sregex_iterator it(s.begin(), s.end(), device), end; it != end; ++it, ++listed) {
    const int vid = std::stoi((*it)[1], nullptr, 0), pid = std::stoi((*it)[2], nullptr, 0);  // decimal or 0x
    if (vid == 0x0e8d && pid == 0x7961) continue;
    if (wsdr::realtek_pid(vid, pid) != wsdr::kPid8812bu) {
      refused++;
      std::printf("%04x:%04x is in the app's USB filter but not an RTL8812BU to wifi-sdr (kUsbAliases)\n", vid, pid);
    }
  }
  std::printf("adapter ids: %d in the USB filter, %d refused by wifi-sdr\n", listed, refused);
  return listed > 0 && refused == 0 ? 0 : 1;
}
