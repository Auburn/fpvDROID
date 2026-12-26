// fpvDROID desktop: the figures of a watch. See watch_figures.h.
#include "watch_figures.h"

#include <algorithm>
#include <cmath>

#include "keeping_up.h"

namespace kp::desk {

namespace levels {
static_assert(kLoadBad == static_cast<int>(KeepingUp::kFullLoad * 100 + 0.5));

namespace {
Level under(int percent, int low, int bad) {
  return percent < bad ? Level::Bad : percent < low ? Level::Low : Level::Ok;
}
}  // namespace

Level lock(int percent) { return under(percent, kLockLow, kLockBad); }
Level corrupt(double share) {
  return share >= kCorruptBad ? Level::Bad : share >= kCorruptLow ? Level::Low : Level::Ok;
}
Level usb(int percent) { return under(percent, kUsbLow, kUsbBad); }
Level load(int percent) { return percent >= kLoadBad ? Level::Bad : percent >= kLoadLow ? Level::Low : Level::Ok; }
Level offset(double mhz) { return std::fabs(mhz) >= kOffsetLow ? Level::Low : Level::Ok; }
}  // namespace levels

std::optional<double> RecentShare::update(int64_t first, int64_t second, int64_t now_ms) {
  if (!_seen.empty()) {
    const Seen &last = _seen.back();
    if (now_ms - last.at > _window || first < last.first || second < last.second) _seen.clear();
  }
  _seen.push_back({now_ms, first, second});
  // measured from the newest count that is a whole window old (the oldest, until there is such a one)
  while (_seen.size() > 2 && _seen[1].at <= now_ms - _window) _seen.pop_front();
  const int64_t a = first - _seen.front().first, b = second - _seen.front().second;
  if (a + b <= 0) return std::nullopt;
  return static_cast<double>(a) / static_cast<double>(a + b);
}

std::optional<double> RecentMean::update(std::optional<double> value, int64_t now_ms) {
  if (value) _seen.push_back({now_ms, *value});
  while (!_seen.empty() && _seen.front().at <= now_ms - _window) _seen.pop_front();
  if (_seen.empty()) return std::nullopt;
  double sum = 0;
  for (const Seen &s : _seen) sum += s.value;
  return sum / static_cast<double>(_seen.size());
}

void WatchFigures::clear() {
  _mhz = 0;
  _usb.clear();
  _corrupt.clear();
  _lock.clear();
  _offset.clear();
}

WatchInfo WatchFigures::update(const RadioStatus &st, const std::string &channel, int mhz, int64_t now_ms) {
  if (_mhz != mhz || _hdzero != st.hdzero) {  // another channel's figures are no measure of this one
    clear();
    _mhz = mhz;
    _hdzero = st.hdzero;
  }
  const auto percent = [](double share) { return static_cast<int>(std::lround(share * 100)); };
  const bool streaming = st.watch_msps > 0;
  WatchInfo w;
  w.channel = channel;
  w.mhz = mhz;
  w.offset_mhz = _offset.update(st.carrier_mhz ? std::optional(*st.carrier_mhz - mhz) : std::nullopt, now_ms);
  w.usb2 = streaming && !st.usb3;
  if (st.video && st.video->locked) w.format = st.video->std;
  w.snr_a = st.antennas ? st.antennas->snr_a : st.snr_db;  // (one path: the watch's own figure is antenna A's)
  if (st.antennas) {
    w.snr_b = st.antennas->snr_b;
    if (st.antennas->diversity == DiversityChoice::Best) w.using_antenna = st.antennas->active;
  }
  // (HDZero's "lock" is its picture or none: its blocks say more. None decoded lately, none of them: there is no
  // picture, or hiding is off, which does not judge them)
  if (st.hdzero) {
    if (st.hdz_blocks) w.corrupt = _corrupt.update(st.hdz_blocks->bad, st.hdz_blocks->all - st.hdz_blocks->bad, now_ms);
  } else if (st.video) {
    if (const auto lock = _lock.update(st.video->lock, now_ms)) w.lock_percent = std::clamp(percent(*lock), 0, 100);
  }
  // (blocks the adapter's stream gave up on never came; ones the app's own queues lost did: KeepingUp)
  if (st.banks >= 0)
    if (const auto came = _usb.update(st.banks, st.stream_dropped, now_ms)) w.usb_percent = percent(*came);
  if (streaming) w.rate_msps = static_cast<int>(std::lround(st.watch_msps));
  w.fell_back = st.fell_back();
  if (st.gain_auto && streaming) w.gain_db = static_cast<int>(std::lround(st.gain_db));
  w.load = std::clamp(percent(st.load), 0, 100);
  w.hdzero = st.hdzero;
  return w;
}

}  // namespace kp::desk
