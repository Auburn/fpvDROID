// fpvDROID desktop: the adapters the app opens, by their USB ids. The same five as the Android app's USB filter
// (android/app/src/main/res/xml/device_filter.xml), wifi-sdr's open (kUsbAliases in session.h), the Windows driver's
// INF (driver/fpvdroid_winusb.inf) and the Linux rule (linux/70-fpvdroid.rules): the platform tests hold them against
// each other.
#pragma once

namespace kp::desk {

struct AdapterId {
  int vid, pid;
};
inline constexpr AdapterId kAdapterIds[] = {
    {0x0bda, 0xb812},  // Realtek RTL8812BU
    {0x2357, 0x0115},  // TP-Link Archer T4U v3
    {0x2357, 0x0116},  // TP-Link Archer T5U Plus
    {0x2357, 0x012d},  // TP-Link Archer T3U
    {0x2357, 0x0138},  // TP-Link Archer T3U Plus
};
inline bool known_adapter(int vid, int pid) {
  for (const AdapterId &a : kAdapterIds)
    if (a.vid == vid && a.pid == pid) return true;
  return false;
}

}  // namespace kp::desk
