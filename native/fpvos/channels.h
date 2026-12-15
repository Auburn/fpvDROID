// The frequencies (MHz) of the fpvOS radio's table that the adapter can be tuned to (the decoder lays its samples out
// for 5839: another frequency is read by naming the adapter's tuning as that much lower or higher).
#pragma once
namespace app {
constexpr int kFpvosChannels[] = {5839, 5878, 5805, 5770, 5740, 5695, 5660, 5620, 5580, 5545, 5510, 5475};
constexpr int kFpvosHome = 5839;
inline int fpvos_number(int mhz) {  // numbered from the lowest frequency up: CH1..
  int n = 1;
  for (int c : kFpvosChannels) n += c < mhz;
  return n;
}
inline bool fpvos_channel(int mhz) {
  for (int c : kFpvosChannels)
    if (c == mhz) return true;
  return false;
}
}  // namespace app
