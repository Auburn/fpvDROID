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
  const auto snr = [](double v) {
    if (!std::isfinite(v) || v <= -90.0) return std::string("null");
    std::ostringstream value;
    value << v;
    return value.str();
  };
  static const char *modes[] = {"idle", "scan", "watch", "test", "sweep"};
  const int64_t t = now_ms();
  // late_busy: of stream_dropped (every block the adapter's stream gave up on since open()), those of the watch
  // now running and of its last FallbackPolicy::kWindowMs that were lost while a processing thread was busy: the
  // host is not keeping up when they add up
  const uint64_t late_busy = _mode == Mode::Watch ? _fb.late_busy(t) : 0;
  // decode_dropped: lost since open() in the queues after the DSP thread, as the processing falls behind: blocks of
  // demodulated video before the analog decoder, and an HDZero watch's blocks, symbol batches and frames
  const uint64_t decode_dropped = _decq.dropped() + _hdz_lost + (_hdz ? _hdz->lost() : 0);
  o << "{\"open\":" << (_open ? "true" : "false") << ",\"usb3\":" << (_superspeed ? "true" : "false")
    << ",\"chip\":" << jstr(_chip) << ",\"rx_state\":" << jstr(wsdr::rx_state_name(rs.state))
    << ",\"rx_error\":" << jstr(rs.error) << ",\"last_fault\":" << jstr(rs.last_fault)
    << ",\"mode\":\"" << modes[static_cast<int>(_mode)] << "\",\"freq_hz\":" << num(_req_hz)
    << ",\"watch_hz\":" << num(_watch_hz) << ",\"fs\":" << num(rs.fs) << ",\"banks\":" << _banks.load()
    << ",\"dropped\":" << _dropped.load() << ",\"decode_dropped\":" << decode_dropped
    << ",\"stream_dropped\":" << rs.mid_drops << ",\"late_busy\":" << late_busy
    << ",\"restarts\":" << rs.restarts << ",\"unwedged\":" << rs.unwedged
    << ",\"gain_retries\":" << rs.gain_retries << ",\"cores_back\":" << _cores_back.load()
    << ",\"dsp_load\":" << num(_load)
    << ",\"kind\":\"" << kind_name(_watch_kind) << "\""
    << ",\"watch_msps\":" << (_mode == Mode::Watch ? wsdr::Receiver::rate_of(_req_rate) / 1e6 : 0)
    << ",\"fallback\":" << (_fb.active() ? "true" : "false") << ",\"dead\":" << (_dead ? "true" : "false")
    << ",\"wedged\":" << (_wedged ? "true" : "false")
    << ",\"offset_tuning\":" << (_offset ? "true" : "false") << ",\"centre_hz\":" << num(rs.centre_hz)
    << ",\"gain_db\":" << num(_gain.asked_db()) << ",\"gain_auto\":" << (_gain.automatic() ? "true" : "false");
  if (_mode == Mode::Scan) o << ",\"scan_step\":" << _step.load() << ",\"scan_steps\":" << _plan_n.load();
  // what the watch says of itself, in the same keys whichever system it decodes
  if (_mode == Mode::Watch && _watch_kind == Kind::Hdz) {
    (_hdz ? _hdz->status() : HdzWatch::Status()).json(o);
  } else {
    o << ",\"decode_load\":" << num(_dload);
    if (_mode == Mode::Watch && _snr_db >= 0) o << ",\"snr_db\":" << num(_snr_db);
    // locked: there is a picture. Most lines find their hsync, or the signal is too weak for that and the decoder
    // holds its grid by the fold of the lines (holding; lock is then the few lines that still find theirs).
    o << ",\"video\":{\"locked\":"
      << (!_vstats.acquiring && (_vstats.lock_recent > 0.5f || _vstats.holding) ? "true" : "false")
      << ",\"holding\":" << (_vstats.holding ? "true" : "false")
      << ",\"lock\":" << num(_vstats.lock_recent) << ",\"std\":" << jstr(_vstats.std_name)
      << ",\"rate\":" << num(_vstats.std_field_hz) << ",\"fps\":" << num(_fps)
      << ",\"static_noise\":";
    const auto quality_stats = std::atomic_load_explicit(&_static_noise_stats, std::memory_order_acquire);
    const uint64_t quality_lines = quality_stats->lines.load(std::memory_order_relaxed);
    const double quality_sum = quality_stats->sum.load(std::memory_order_relaxed);
    o << (quality_lines ? quality_sum / static_cast<double>(quality_lines) : 1.0)
      << ",\"static_noise_lines\":" << quality_lines;
    o
      << ",\"acquisitions\":" << _vstats.acquisitions << ",\"losses\":" << _vstats.losses
      << ",\"rephases\":" << _vstats.rephases << ",\"colour\":" << (_vstats.colour ? "true" : "false")
      << ",\"burst_error_rad\":" << num(_vstats.burst_err)
      << ",\"sync_snr_db\":" << num(_vstats.sync_snr)
      << ",\"decoded_frames\":" << _vstats.frames << "}";
    const auto &d = _comb_status.s;
    // "diversity": "off", "combine" or "best"; "active", "switches": in Best, the path in use (0 = A, 1 = B) and the
    // changes of path in the last second
    o << ",\"antennas\":{\"diversity\":" << jstr(diversity_name(_comb_status.mode)) << ",\"active\":" << d.active
      << ",\"switches\":" << d.switches << ",\"snr_a\":" << snr(d.snr_a_db)
      << ",\"snr_b\":" << snr(d.snr_b_db) << ",\"snr_c\":" << snr(d.snr_c_db) << ",\"b_share\":" << num(d.b_share)
      << ",\"a_fade\":" << num(d.a_fade) << ",\"rescued\":" << num(d.rescued) << ",\"coherence\":" << num(d.coherence)
      << ",\"lag\":" << d.lag << ",\"lag_measured\":" << (d.lag_measured ? "true" : "false") << "}";
  }
  const char *fusion_clock_state = "unlocked";
  switch (_fusion_status.clock_state) {
    case FusionClockLockState::Unlocked: fusion_clock_state = "unlocked"; break;
    case FusionClockLockState::Acquiring: fusion_clock_state = "acquiring"; break;
    case FusionClockLockState::Locked: fusion_clock_state = "locked"; break;
    case FusionClockLockState::Holdover: fusion_clock_state = "holdover"; break;
  }
  const auto &fd = _fusion_status.diagnostics;
  o << ",\"fusion\":{\"active\":" << (_fusion_status.active ? "true" : "false")
    << ",\"clock_state\":" << jstr(fusion_clock_state)
    << ",\"queue_a\":" << _fusion_status.queue_depth_a << ",\"queue_b\":" << _fusion_status.queue_depth_b
    << ",\"queue_high_water_a\":" << _fusion_status.queue_high_water_a
    << ",\"queue_high_water_b\":" << _fusion_status.queue_high_water_b
    << ",\"overflow_a\":" << _fusion_status.overflow_a << ",\"overflow_b\":" << _fusion_status.overflow_b
    << ",\"last_overflow_time_a_ns\":" << _fusion_status.last_overflow_time_a_ns
    << ",\"last_overflow_time_b_ns\":" << _fusion_status.last_overflow_time_b_ns
    << ",\"overflow_time_clock\":\"native_steady_clock_epoch_ns\""
    << ",\"counter_scope\":\"since_fusion_runtime_start\""
    << ",\"fused_rows\":" << fd.fused_rows << ",\"fallback_a_rows\":" << fd.fallback_a_rows
    << ",\"fallback_b_rows\":" << fd.fallback_b_rows
    << ",\"fused_a_pixels\":" << fd.fused_a_pixels << ",\"fused_b_pixels\":" << fd.fused_b_pixels
    << ",\"fallback_a_pixels\":" << fd.fallback_a_pixels << ",\"fallback_b_pixels\":" << fd.fallback_b_pixels
    << ",\"window_a_pixels\":" << fd.window_a_pixels << ",\"window_b_pixels\":" << fd.window_b_pixels
    << ",\"contribution_window_ms\":1000,\"no_output_rows\":" << fd.no_output_rows
    << ",\"fallback_wait_expiries\":" << fd.fallback_wait_expiries
    << ",\"fallback_without_eligible_source\":" << fd.fallback_without_eligible_source
    << ",\"stale_fallback_rejections\":" << fd.stale_fallback_rejections
    << ",\"holdover_rejections\":" << fd.holdover_rejections
    << ",\"pair_rejections\":" << fd.pair_rejections
    << ",\"skew_rejections\":" << fd.skew_rejections
    << ",\"mismatch_rejections\":" << fd.mismatch_rejections
    << ",\"invalid_clock_rejections\":" << fd.invalid_clock_rejections
    << ",\"registration_rejections\":" << fd.registration_rejections
    << ",\"registration_fallbacks\":" << fd.registration_fallbacks
    << ",\"pair_skew_us\":" << num(fd.last_pair_skew_s * 1e6)
    << ",\"maximum_pair_skew_us\":" << num(fd.maximum_absolute_pair_skew_s * 1e6)
    << ",\"pair_age_a_ms\":" << num(fd.last_pair_age_a_s * 1e3)
    << ",\"pair_age_b_ms\":" << num(fd.last_pair_age_b_s * 1e3)
    << ",\"clock_offset_us\":" << num(fd.last_clock_offset_s * 1e6)
    << ",\"clock_drift_ppm\":" << num(fd.last_clock_drift_ppm)
    << ",\"clock_uncertainty_valid\":" << (fd.clock_observations > 0 && std::isfinite(fd.last_clock_uncertainty_s) ? "true" : "false")
    << ",\"clock_uncertainty_us\":" << num(fd.last_clock_uncertainty_s * 1e6)
    << ",\"clock_observations\":" << fd.clock_observations
    << ",\"clock_rejections\":" << fd.clock_rejections
    << ",\"registration_valid\":" << (fd.last_registration_valid ? "true" : "false")
    << ",\"registration_confidence\":" << num(fd.last_registration_confidence)
    << ",\"registration_confidence_scope\":\"last_registration_observation\""
    << ",\"registration_error\":" << num(fd.last_registration_error)
    << ",\"assembler_accepted_rows\":" << _fusion_status.assembler.accepted_rows
    << ",\"assembler_rejected_rows\":" << _fusion_status.assembler.rejected_rows
    << ",\"assembler_invalid_rows\":" << _fusion_status.assembler.invalid_rows
    << ",\"assembler_field_start_rejections\":" << _fusion_status.assembler.field_start_rejections
    << ",\"assembler_row_order_rejections\":" << _fusion_status.assembler.row_order_rejections
    << ",\"assembler_published_batches\":" << _fusion_status.assembler.published_batches
    << ",\"assembler_completed_fields\":" << _fusion_status.assembler.completed_fields
    << ",\"assembler_aborted_fields\":" << _fusion_status.assembler.aborted_fields
    << ",\"assembler_active_rows\":" << _fusion_status.assembler.active_rows
    << ",\"assembler_waiting_for_row_zero\":" << (_fusion_status.assembler.waiting_for_row_zero ? "true" : "false")
    << ",\"assembler_last_reject\":" << _fusion_status.assembler.last_reject
    << ",\"frame_gate_forwarded\":" << _fusion_status.frame_gate_forwarded
    << ",\"frame_gate_hidden\":" << _fusion_status.frame_gate_hidden << "}";
  o << ",\"test\":" << (_test_result.empty() ? "null" : _test_result);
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

std::string Radio::spectrum_json(double lo_hz, double hi_hz) {
  std::lock_guard<std::mutex> l(_m);
  const double at = _mode == Mode::Sweep || _mode == Mode::Scan ? _req_hz : 0;
  return _band.json(lo_hz, hi_hz, at, 2 * ScanPlan::kEdge, _mode == Mode::Sweep ? _sweep.passes() : 0);
}

// What the adapter's stream has counted since the adapter was opened, as the status line of either kind of watch has
// it. stale: blocks that came with samples the ADC never wrote (wsdr::RxStatus::stale): a steady share of all blocks
// (~4900 a second at 40 MS/s) is a host that sends too slowly for the rate.
static std::string stream_log(const wsdr::RxStatus &rs) {
  char s[160];
  std::snprintf(s, sizeof s, "stale %llu, restarts %llu, unwedged %llu, gain retries %u",
                (unsigned long long)rs.stale, (unsigned long long)rs.restarts, (unsigned long long)rs.unwedged,
                rs.gain_retries);
  return s;
}

// Under _m, every few seconds of a watch.
void Radio::log_watch(const wsdr::RxStatus &rs) {
  const std::string stream =
      stream_log(rs) + _stream_account.line({rs.banks, rs.polls, rs.submit_ns, rs.pass_ns}) + ", cores put back " +
      std::to_string(_cores_back.load());
  if (_watch_kind == Kind::Hdz) {
    KP_LOGI("status: HDZero %.1f MHz, gain %.0f dB, load resample %.0f%%, dropped usb %llu stream %llu, %s, %s",
            _watch_hz / 1e6, _gain.asked_db(), _load * 100, (unsigned long long)_dropped.load(),
            (unsigned long long)rs.mid_drops, stream.c_str(),
            (_hdz ? _hdz->status() : HdzWatch::Status()).log().c_str());
    return;
  }
  KP_LOGI("status: watch %.1f MHz, gain %.0f dB, stream %.0f counts, cpu demod %.0f%% decode %.0f%%, dropped "
          "stream %llu usb %llu decode %llu, %s, %s %s%s lock %.2f fps %.0f, acq %llu "
          "lost %llu rephase %llu, level jumps %llu, fields coasted %llu put right %llu, holds %llu, sync snr "
          "%.1f, channel filter %.0f MHz, torn frames hidden %llu",
          _watch_hz / 1e6, _gain.asked_db(), _gain.size(),
          _load * 100, _dload * 100, (unsigned long long)rs.mid_drops,
          (unsigned long long)_dropped.load(), (unsigned long long)_decq.dropped(),
          stream.c_str(), _vstats.std_name,
          _vstats.colour ? "colour" : "grey", _vstats.holding ? " held" : "", _vstats.lock_recent, _fps,
          (unsigned long long)_vstats.acquisitions, (unsigned long long)_vstats.losses,
          (unsigned long long)_vstats.rephases, (unsigned long long)_vstats.level_jumps,
          (unsigned long long)_vstats.fields_coasted, (unsigned long long)_vstats.starts_put_right,
          (unsigned long long)_vstats.holds, _vstats.sync_snr, _vstats.filter_mhz,
          (unsigned long long)_gate.hidden());
}

}  // namespace kp
