// fpvDROID radio: what the Radio says of itself: its status and the band picture for the app (polled), and the watch
// that is on in a line of the log.
#include <cmath>
#include <cstdio>
#include <sstream>

#include "log.h"
#include "radio.h"
#include "receiver.h"

namespace kp {

static std::string jstr(const std::string &s) {
  std::string o = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\') o += '\\';
    if (static_cast<unsigned char>(c) < 0x20) continue;
    o += c;
  }
  return o + "\"";
}

// The RX-DMA stalls the adapter's stream got over since the adapter was opened: freed inside the bank by the onboard
// program's pulse (wsdr::RxStatus::rxdma_pulses), and by a new start after a pulse from the host (rxdma_stalls: each
// such run ends on the stall; patches/c2h-wedge.md).
static uint64_t unwedged(const wsdr::RxStatus &rs) { return rs.rxdma_pulses + rs.rxdma_stalls; }

const char *Radio::name(Stopped s) {
  switch (s) {
    case Stopped::No: return "";
    case Stopped::Wedged: return "wedged";
    case Stopped::Usb2TooSlow: return "usb2_too_slow";
    case Stopped::Other: break;
  }
  return "other";
}

std::string Radio::status_json() {
  std::ostringstream o;
  wsdr::RxStatus rs;
  {
    std::lock_guard<std::mutex> l(_rxm);
    if (_rx) rs = _rx->status();
  }
  std::lock_guard<std::mutex> l(_m);
  // A JSON number or nothing: a nan or inf printed as it comes is not JSON, and a reader may choke on it or,
  // worse, take it for a string (Android's does).
  const auto num = [](double v) { return std::isfinite(v) ? v : 0.0; };
  static const char *modes[] = {"idle", "scan", "watch", "test", "sweep"};
  const int64_t t = now_ms();
  // late_busy: of stream_dropped (every block the adapter's stream gave up on since open()), those of the watch
  // now running and of its last FallbackPolicy::kWindowMs that were lost while a processing thread was busy: the
  // host is not keeping up when they add up
  const uint64_t late_busy = _mode == Mode::Watch ? _fb.late_busy(t) : 0;
  o << "{\"open\":" << (_open ? "true" : "false") << ",\"usb3\":" << (_superspeed ? "true" : "false")
    << ",\"chip\":" << jstr(_chip) << ",\"rx_state\":" << jstr(wsdr::rx_state_name(rs.state))
    << ",\"rx_error\":" << jstr(rs.error) << ",\"last_fault\":" << jstr(rs.last_fault)
    << ",\"mode\":\"" << modes[static_cast<int>(_mode)] << "\",\"freq_hz\":" << num(_req_hz)
    << ",\"watch_hz\":" << num(_watch_hz) << ",\"fs\":" << num(rs.fs) << ",\"banks\":" << _banks.load()
    << ",\"dropped\":" << _q.dropped() << ",\"decode_dropped\":" << decode_dropped()
    << ",\"stream_dropped\":" << rs.drops << ",\"late_busy\":" << late_busy
    << ",\"restarts\":" << rs.restarts << ",\"unwedged\":" << unwedged(rs) << ",\"holed\":" << rs.holed
    << ",\"gain_retries\":" << rs.gain_retries << ",\"cores_back\":" << _cores_back.load()
    << ",\"dsp_load\":" << num(_load)
    << ",\"kind\":\"" << kind_name(_watch_kind) << "\""
    << ",\"watch_msps\":" << (_mode == Mode::Watch ? wsdr::Receiver::rate_of(_req_rate) / 1e6 : 0)
    << ",\"fallback\":" << (_fb.active() ? "true" : "false") << ",\"stopped\":\"" << name(_stopped)
    << "\",\"usb2_mb_s\":" << num(_usb2_mb_s)
    << ",\"offset_tuning\":" << (_offset ? "true" : "false") << ",\"centre_hz\":" << num(rs.centre_hz)
    << ",\"gain_db\":" << num(_gain.asked_db()) << ",\"gain_auto\":" << (_gain.automatic() ? "true" : "false");
  if (_mode == Mode::Scan) o << ",\"scan_step\":" << _step.load() << ",\"scan_steps\":" << _plan_n.load();
  // what the watch says of itself, in the same keys whichever system it decodes
  // "carrier_mhz": where the VTX watched is, as measured (MHz; none while it is not): an HDZero VTX's by its
  // carrier loop, an analog one's by the middle of its power (carrier_centre)
  if (_mode == Mode::Watch && _watch_kind == Kind::Hdz) {
    const HdzWatch::Status hs = _hdz ? _hdz->status() : HdzWatch::Status();
    hs.json(o);
    if (hs.fe.locked && rs.centre_hz > 0) o << ",\"carrier_mhz\":" << num((rs.centre_hz + hs.fe.carrier_hz) / 1e6);
  } else {
    (_analog ? _analog->status() : AnalogWatch::Status()).json(o);
    if (_mode == Mode::Watch && _snr_db >= 0) o << ",\"snr_db\":" << num(_snr_db);
    if (_mode == Mode::Watch && _carrier_hz > 0) o << ",\"carrier_mhz\":" << num(_carrier_hz / 1e6);
    const auto &d = _comb_status.s;
    // "diversity": "off", "combine" or "best"; "active", "switches": in Best, the path in use (0 = A, 1 = B) and the
    // changes of path in the last second
    o << ",\"antennas\":{\"diversity\":" << jstr(diversity_name(_comb_status.mode)) << ",\"active\":" << d.active
      << ",\"switches\":" << d.switches << ",\"snr_a\":" << num(d.snr_a_db)
      << ",\"snr_b\":" << num(d.snr_b_db) << ",\"snr_c\":" << num(d.snr_c_db) << ",\"b_share\":" << num(d.b_share)
      << ",\"a_fade\":" << num(d.a_fade) << ",\"rescued\":" << num(d.rescued) << ",\"coherence\":" << num(d.coherence)
      << ",\"lag\":" << d.lag << ",\"lag_measured\":" << (d.lag_measured ? "true" : "false") << "}";
  }
  // the last stream test over, or the one under way as it is now: also while no bank comes, which is news itself
  o << ",\"test\":";
  if (!_test_result.empty()) o << _test_result;
  else if (_mode == Mode::Test) o << _test.json(test_counts(rs), t, _usb_core.core(), false);
  else o << "null";
  o << ",\"pilots\":[";
  const auto &pilots = _pilots.list();
  for (size_t i = 0; i < pilots.size(); i++) {
    const auto &p = pilots[i];
    o << (i ? "," : "") << "{\"mhz\":" << num(p.mhz) << ",\"kind\":\"" << kind_name(p.kind)
      << "\",\"name\":" << jstr(p.name) << ",\"std\":" << jstr(p.std_name) << ",\"snr\":" << num(p.snr_db);
    if (p.kind == Kind::Hdz) o << ",\"evm\":" << num(p.evm_db);
    o << ",\"age_s\":" << (t - p.seen_ms) / 1000 << "}";
  }
  o << "]}";
  return o.str();
}

std::string Radio::recording_json() {
  const Recording::Progress p = _rec.progress();
  const auto num = [](double v) { return std::isfinite(v) ? v : 0.0; };
  std::ostringstream o;
  o << "{\"waiting\":" << jstr(p.waiting) << ",\"busy\":" << jstr(p.busy) << ",\"done_s\":" << num(p.done_s)
    << ",\"total_s\":" << num(p.total_s) << ",\"writing_out\":" << (p.writing_out ? "true" : "false")
    << ",\"written\":" << num(p.written) << ",\"last\":" << jstr(p.last) << ",\"last_end\":\""
    << Recording::name(p.last_end) << "\",\"last_bytes\":" << p.last_bytes << ",\"last_crc32\":" << p.last_crc << "}";
  return o.str();
}

std::string Radio::spectrum_json(double lo_hz, double hi_hz) {
  std::lock_guard<std::mutex> l(_m);
  const double at = _mode == Mode::Sweep || _mode == Mode::Scan ? _req_hz : 0;
  return _band.json(lo_hz, hi_hz, at, 2 * ScanPlan::kEdge, _mode == Mode::Sweep ? _sweep.passes() : 0);
}

// Under _m: the adapter's stream, as the status line of either kind of watch and of a stream test has it. What it has
// counted since the adapter was opened; and since the last such line what its thread has cost, and how late blocks came.
// stale: blocks that came with samples the ADC never wrote (wsdr::RxStatus::stale): a steady share of all blocks
// (~4900 a second at 40 MS/s) is a host that sends too slowly for the rate. holed: blocks that came with a quarter or
// two lost on the way, zeros in their place (wsdr::BankMeta::holes), each of which the stream would once have dropped.
std::string Radio::stream_log(const wsdr::RxStatus &rs) {
  char counted[192], late[96];
  std::snprintf(counted, sizeof counted, "stale %llu, restarts %llu, unwedged %llu, holed %llu, gain retries %u",
                (unsigned long long)rs.stale, (unsigned long long)rs.restarts, (unsigned long long)unwedged(rs),
                (unsigned long long)rs.holed, rs.gain_retries);
  const BankClock::Waits waits = _bank_clock.waits();
  std::snprintf(late, sizeof late, ", blocks up to %.1f ms late (%u waits over %.0f ms), cores put back %llu",
                waits.worst_ms, waits.long_ones, BankClock::kLong * 1e3, (unsigned long long)_cores_back.load());
  return counted + _stream_account.line({rs.banks, rs.polls, rs.submit_ns, rs.pass_ns}) + late;
}

// Lost since open() in the queues after the DSP thread, as the processing falls behind: an analog watch's blocks before
// its demodulator and before its decoder, and an HDZero watch's blocks, symbol batches and frames.
uint64_t Radio::decode_dropped() const {
  return _watch_lost + (_analog ? _analog->lost() : 0) + (_hdz ? _hdz->lost() : 0);
}

StreamTest::Counts Radio::test_counts(const wsdr::RxStatus &rs) const {
  return {rs.stale, rs.holed, unwedged(rs), rs.restarts, rs.port_resets, decode_dropped()};
}

void Radio::log_test(const wsdr::RxStatus &rs) {
  KP_LOGI("status: stream test %.0f MS/s, dropped usb %llu stream %llu, %s, cpu dsp %.0f%% %s",
          wsdr::Receiver::rate_of(_test_rate) / 1e6, (unsigned long long)_q.dropped(), (unsigned long long)rs.drops,
          stream_log(rs).c_str(), _load * 100, (_analog ? _analog->status() : AnalogWatch::Status()).log().c_str());
}

// Under _m, every few seconds of a watch.
void Radio::log_watch(const wsdr::RxStatus &rs) {
  const std::string stream = stream_log(rs);
  if (_watch_kind == Kind::Hdz) {
    KP_LOGI("status: HDZero %.1f MHz, gain %.0f dB, load resample %.0f%%, dropped usb %llu stream %llu, %s, %s",
            _watch_hz / 1e6, _gain.asked_db(), _load * 100, (unsigned long long)_q.dropped(),
            (unsigned long long)rs.drops, stream.c_str(),
            (_hdz ? _hdz->status() : HdzWatch::Status()).log().c_str());
    return;
  }
  KP_LOGI("status: watch %.1f MHz, gain %.0f dB, stream %.0f counts, dropped stream %llu usb %llu, %s, torn frames "
          "hidden %llu, cpu dsp %.0f%% %s",
          _watch_hz / 1e6, _gain.asked_db(), _gain.size(), (unsigned long long)rs.drops,
          (unsigned long long)_q.dropped(), stream.c_str(), (unsigned long long)_gate.hidden(), _load * 100,
          (_analog ? _analog->status() : AnalogWatch::Status()).log().c_str());
}

}  // namespace kp
