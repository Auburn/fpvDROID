// SPDX-License-Identifier: GPL-2.0-or-later
//
// Pure timing, USB-stream, and probe-gating invariants for fpvOS (used by solo.h and wifi_video.h,
// verified directly by native/tests/fpvos_regression_tests.cpp).
#pragma once
#include <algorithm>
#include <cstddef>

namespace fpvos {

// RTL8812BU continuous streaming guard time (matches wsdr Receiver::continuous_guard_us):
// 40 MS/s needs 4 us guard so a 64 KiB bank (~180 us on USB 3) has ~20.8 us headroom before ADC wraps.
inline constexpr int stream_guard_us(bool forty) { return forty ? 4 : 20; }

// On-chip late-bank skip threshold (matches wsdr Receiver kShipUsb3Us = 180 us at 40 MS/s, 165 us at 20 MS/s).
inline constexpr double stream_skip_late_us(bool forty) {
  const double bank_us = forty ? 204.8 : 409.6;
  const double ship_us = forty ? 180.0 : 165.0;
  const double v = bank_us - double(stream_guard_us(forty)) - ship_us;
  return v > 5.0 ? v : 5.0;
}

// Receive-only listen() MUST keep RX-DMA unwedge enabled (S25 Ultra stalls RX-DMA even without TX).
inline constexpr unsigned listen_rxdma_pulse_us(unsigned unwedge_us) { return unwedge_us; }

// Command reply burst cap: 4 full passes through command_numbers (32 replies / ~180 ms) for reliable
// link-up & settings delivery without starving rate-control headers for 676 ms.
inline constexpr size_t command_reply_cap(size_t command_numbers) { return 4 * command_numbers; }

// Probe false-positive guard: failed 20/40 MHz probe decodes while on 5 MHz must NEVER be counted as
// link losses or trigger broke()/want_key().
inline constexpr bool should_count_wide_burst(bool read, bool active) { return read || active; }

// Window during which Phy20/Phy40 stays active after the last valid wide block: long enough to survive
// a ~36 ms retime restart without resetting Phy20, short enough to fall back to 5 MHz promptly.
inline constexpr int wide_heard_window_ms() { return 400; }

}  // namespace fpvos
