// fpvDROID radio: the stream test's count. See stream_test.h.
#include "stream_test.h"

#include <algorithm>
#include <cmath>
#include <sstream>

#include "fallback_policy.h"

namespace kp {

namespace {
constexpr double kBankSamples = 8192;  // (wsdr::Stream8822b::kBankSamples)
}

void StreamTest::start(double fs, double seconds, const Counts &so_far, int64_t t_ms) {
  *this = StreamTest();
  _fs = fs;
  _for_ms = static_cast<int64_t>(seconds * 1000);
  _before = so_far;
  _asked_ms = t_ms;
  _grace_ms = FallbackPolicy::kGraceMs;
}

bool StreamTest::bank(uint64_t seq, uint32_t gen, int quarters, bool reset, int64_t t_ms, uint32_t passed_over) {
  const BankOrder::Step step = _order.next(seq, gen);
  if (_banks++ == 0) {
    _t0_ms = _last_ms = t_ms;
    _runs = 1;
    return _for_ms <= 0;
  }
  const int64_t t = t_ms - _t0_ms, before = _last_ms - _t0_ms;
  _last_ms = t_ms;
  _longest_ms = std::max(_longest_ms, t - before);
  if (quarters > 0) lose(quarters / 4.0, t, t);
  _passed_over += passed_over;
  using Auto = FallbackPolicy;
  const auto old = [&](int64_t at) { return t - at > Auto::kWindowMs; };
  if (step.restarted) {
    _runs++;
    const double banks = std::max(0.0, static_cast<double>(t - before) / 1000 * _fs / kBankSamples - passed_over);
    lose(banks, before, t);
    if (reset) {
      _reset_lost += banks;
      _grace_ms = t + Auto::kGraceMs;
      _drops.clear(), _restarts.clear();
    }
    if (t >= _grace_ms) _restarts.push_back(t);
    while (!_restarts.empty() && old(_restarts.front())) _restarts.pop_front();
    if (_leaves_ms < 0 && _restarts.size() >= static_cast<size_t>(Auto::kFaults)) _leaves_ms = t;
  } else if (step.missing > passed_over) {
    const uint64_t n = std::min<uint64_t>(step.missing - passed_over, 1000000);  // (a number that went back is very many)
    _gaps++;
    _missing += n;
    lose(static_cast<double>(n), before, t);
    if (t >= _grace_ms) _drops.emplace_back(t, n);
    while (!_drops.empty() && old(_drops.front().first)) _drops.pop_front();
    uint64_t lately = 0;
    for (const auto &d : _drops) lately += d.second;
    if (_leaves_ms < 0 && lately >= static_cast<uint64_t>(Auto::kDrops)) _leaves_ms = t;
  }
  return t >= _for_ms;
}

void StreamTest::lose(double banks, int64_t from_ms, int64_t to_ms) {
  _lost += banks;
  const int64_t first = from_ms / 1000, last = to_ms / 1000;
  _lost_in.resize(std::max(_lost_in.size(), static_cast<size_t>(last) + 1));
  for (int64_t s = first; s <= last; s++) {  // each second its share of the time
    const double share = first == last ? 1
                                       : static_cast<double>(std::min(to_ms, (s + 1) * 1000) - std::max(from_ms, s * 1000)) /
                                             static_cast<double>(to_ms - from_ms);
    _lost_in[static_cast<size_t>(s)] += static_cast<float>(banks * share);
  }
}

int StreamTest::bad_seconds() const {
  return static_cast<int>(std::count_if(_lost_in.begin(), _lost_in.end(), [](float l) { return l >= 1; }));
}

uint64_t StreamTest::expected() const { return _banks ? 1 + static_cast<uint64_t>(seconds() * _fs / kBankSamples) : 0; }

std::string StreamTest::json(const Counts &now, int64_t t_ms, int usb_core, bool done) const {
  // (the counts are all 0 once the adapter is closed)
  const auto since = [&](uint64_t Counts::*n) { return now.*n > _before.*n ? now.*n - _before.*n : 0; };
  const int64_t waiting = done ? 0 : t_ms - (_banks ? _last_ms : _asked_ms);
  std::ostringstream o;
  o << "{\"rate_msps\":" << _fs / 1e6 << ",\"tuned\":" << (_tuned ? "true" : "false") << ",\"seconds\":" << seconds() << ",\"banks\":" << _banks
    << ",\"expected\":" << expected() << ",\"lost\":" << static_cast<uint64_t>(std::ceil(_lost))
    << ",\"reset_lost\":" << static_cast<uint64_t>(std::ceil(_reset_lost))
    << ",\"bad_seconds\":" << bad_seconds() << ",\"auto_leaves_s\":" << auto_leaves_s() << ",\"seq_gaps\":" << _gaps
    << ",\"missing\":" << _missing << ",\"stream_runs\":" << _runs << ",\"longest_ms\":" << std::max(_longest_ms, waiting)
    << ",\"stale\":" << since(&Counts::stale) << ",\"holed\":" << since(&Counts::holed)
    << ",\"unwedged\":" << since(&Counts::unwedged) << ",\"restarts\":" << since(&Counts::restarts)
    << ",\"port_resets\":" << since(&Counts::port_resets)
    << ",\"queue_dropped\":" << _passed_over << ",\"usb_core\":" << usb_core
    << ",\"done\":" << (done ? "true" : "false") << "}";
  return o.str();
}

}  // namespace kp
