// SPDX-License-Identifier: GPL-2.0-or-later
// Regression tests for fpvOS stream policy, air power, air settings, bind state, video modes, and commands.
#include <cmath>
#include <cstdio>

#include "../fpvos/air_power.h"
#include "../fpvos/air_settings.h"
#include "../fpvos/bind_state.h"
#include "../fpvos/commands.h"
#include "../fpvos/stream_policy.h"
#include "../fpvos/video_modes.h"

namespace {
int failed = 0;
#define CHECK(x) \
  if (!(x)) std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #x), failed++
}  // namespace

int main() {
  // 1. RTL8812BU 40 MS/s vs 20 MS/s streaming invariants (prevents 34% bank loss & RX-DMA listen stalls)
  {
    CHECK(fpvos::stream_guard_us(true) == 4);
    CHECK(fpvos::stream_guard_us(false) == 20);
    CHECK(std::fabs(fpvos::stream_skip_late_us(true) - 20.8) < 0.05);
    CHECK(std::fabs(fpvos::stream_skip_late_us(false) - 224.6) < 0.05);
    CHECK(fpvos::listen_rxdma_pulse_us(100) == 100);
    CHECK(fpvos::listen_rxdma_pulse_us(2000) == 2000);
    CHECK(fpvos::command_reply_cap(8) == 32);
    CHECK(fpvos::wide_heard_window_ms() >= 350 && fpvos::wide_heard_window_ms() <= 600);
  }

  // 2. Wide probe false-positive gating (prevents 5 MHz MCS crashes and spurious keyframe storms)
  {
    CHECK(!fpvos::should_count_wide_burst(false, false));  // probe miss on 5 MHz MUST be ignored
    CHECK(fpvos::should_count_wide_burst(true, false));    // first valid 20/40 MHz block MUST be counted
    CHECK(fpvos::should_count_wide_burst(false, true));    // real loss while 20/40 MHz active MUST be counted
    CHECK(fpvos::should_count_wide_burst(true, true));
  }

  // 3. Model-aware AirPowerControl (uses Type 4 low_setting, never low_power)
  {
    CHECK(fpvos::air_power_clamp(200, "Ascent Lite", false, false) == 100);
    CHECK(fpvos::air_power_clamp(201, "Ascent Lite", false, false) == 101);  // AUTO preserved
    CHECK(fpvos::air_power_clamp(400, "P1 Air", true, true) == 200);         // P1 Air max 23 dBm -> 200 mW
    CHECK(fpvos::air_power_clamp(500, "Draco", true, true) == 500);
    CHECK(fpvos::air_power_clamp(4000, "GT Pro", true, true) == 4000);

    fpvos::AirPowerControl ctrl;
    ar8030::AirReport rep{};
    rep.count = 1;
    rep.power = 100;
    rep.low_power = 1;    // currently at low power (disarmed)
    rep.low_setting = 0;  // Type 4 says standby is OFF
    int send_mw = 0;
    // Want standby = 0 (already matches low_setting == 0) -> must NOT ask standby even though low_power == 1
    int flags = ctrl.step(100, 0, rep, true, 1000, send_mw);
    CHECK((flags & fpvos::AirPowerControl::kAskLow) == 0);
    // Want standby = 1 -> differs from low_setting == 0 -> asks standby
    flags = ctrl.step(100, 1, rep, true, 3000, send_mw);
    CHECK((flags & fpvos::AirPowerControl::kAskLow) != 0);
  }

  // 4. AirSettingsState: Keep by default, capability gating, Rotate-while-armed guard, older-firmware fallback
  {
    fpvos::AirSettingsState st;
    std::array<int32_t, fpvos::kAirSetCount> want;
    want.fill(fpvos::kAirSetUnset);
    ar8030::AirReport rep{};
    rep.count = 1;
    rep.infos = 1;
    rep.has = ar8030::kCamRotate | ar8030::kCamEv;
    const fpvos::Id air = {1, 2, 3, 4};
    CHECK(st.step(want, rep, air, true, false) == -1);

    // Rotate deferred while armed, sent once disarmed
    want[fpvos::kSetRotate] = 1;
    CHECK(st.step(want, rep, air, true, true) == -1);
    CHECK(st.step(want, rep, air, true, false) == fpvos::kSetRotate);
    // Not re-sent once sent for same (air, run)
    CHECK(st.step(want, rep, air, true, false) == -1);

    // Older firmware (no info/has): capability-free strategy still sends
    ar8030::AirReport old{};
    old.count = 1;
    old.has = 0;
    want[fpvos::kSetStrategy] = 2;
    CHECK(st.step(want, old, air, true, false) == fpvos::kSetStrategy);
  }

  // 5. BindControl: 120 s window + 6 s Ok/Failed result hold
  {
    fpvos::BindControl b;
    b.open(1000);
    CHECK(b.state == fpvos::BindState::Running);
    CHECK(b.left_s(1000) == 120);
    b.done(5000);
    CHECK(b.state == fpvos::BindState::Ok);
    b.step(10999);
    CHECK(b.state == fpvos::BindState::Ok);
    b.step(11001);
    CHECK(b.state == fpvos::BindState::Idle);
    b.open(20000);
    b.step(20000 + fpvos::kBindWindowMs + 1);
    CHECK(b.state == fpvos::BindState::Failed);
  }

  // 6. Video modes synthesis & commands bounds
  {
    ar8030::AirReport mr{};
    mr.infos = 1;
    mr.video_keys = ar8030::kVid720p90 | ar8030::kVid1080p120;
    const std::string synth = fpvos::video_modes_string(mr);
    CHECK(synth.find("1920x1080@60") != std::string::npos);
    CHECK(synth.find("1280x720@90") != std::string::npos);
    CHECK(synth.find("1920x1080@120") != std::string::npos);

    kp::reply::Command cmd;
    CHECK(kp::reply::command_of("power4001", cmd) && cmd.code == 0x22);
    CHECK(!kp::reply::command_of("power4002", cmd));
    CHECK(kp::reply::command_of("awb-1", cmd) && cmd.code == 0x05);
    CHECK(kp::reply::command_of("awb6500", cmd) && cmd.code == 0x05);
    CHECK(kp::reply::command_of("dnr5", cmd) && cmd.code == 0x1B);
    CHECK(!kp::reply::command_of("dnr6", cmd));
    CHECK(kp::reply::command_of("list5740,5770,5805,5839", cmd) && cmd.code == 0x29);
    CHECK(kp::reply::command_of("hop5839", cmd) && cmd.code == 0x21);
  }

  // 7. Type 0x50 info parser wire format (matches kestrel-air KA_MSG_INFO & tinkerglass ar8030_osd.c)
  {
    const std::string text = "model=Ascent Lite+\npwr400=1";
    const size_t body = text.size() + 1;  // includes trailing NUL/type byte per KA_MSG_INFO
    std::vector<uint8_t> pkt(7 + body + 4, 0);
    pkt[0] = 0xFE;
    pkt[1] = 0xA5;
    pkt[3] = 1;
    pkt[4] = uint8_t((body << 4) & 0xFF);
    pkt[5] = uint8_t((body >> 4) & 0xFF);
    pkt[2] = uint8_t(pkt[3] + pkt[4] + pkt[5]);
    pkt[6] = 0x50;
    std::memcpy(pkt.data() + 7, text.data(), text.size());
    const uint32_t crc = ar8030::crc32c_raw(pkt.data(), 7 + body);
    pkt[7 + body + 0] = uint8_t(crc & 0xFF);
    pkt[7 + body + 1] = uint8_t((crc >> 8) & 0xFF);
    pkt[7 + body + 2] = uint8_t((crc >> 16) & 0xFF);
    pkt[7 + body + 3] = uint8_t((crc >> 24) & 0xFF);
    ar8030::Osd osd;
    osd.push(pkt.data(), pkt.size());
    CHECK(osd.air().model == "Ascent Lite+");
    CHECK((osd.air().has & ar8030::kAirPwr400) != 0);
  }

  // 8. Join-phase telemetry race: info/versions arriving BEFORE linked=true must NOT block power or camera settings
  {
    fpvos::AirPowerControl pwr;
    fpvos::AirSettingsState cam;
    ar8030::AirReport rep{};
    rep.count = 5;
    rep.versions = 1;
    rep.infos = 1;
    rep.fine_power = true;
    rep.model = "Ascent Lite+";
    rep.power = 100;
    rep.has = ar8030::kCamEv;
    int send_mw = 0;
    // Simulate ticks during 5.5 s join (linked=false) after info already arrived
    CHECK(pwr.step(150, -1, rep, false, 1000, send_mw) == 0);
    std::array<int32_t, fpvos::kAirSetCount> want;
    want.fill(fpvos::kAirSetUnset);
    want[fpvos::kSetEv] = -10;
    const fpvos::Id air = {9, 8, 7, 6};
    CHECK(cam.step(want, rep, air, false, false) == -1);
    // Now linked=true without needing a second Type 0x50 / Type 4 packet
    rep.count = 6;
    CHECK((pwr.step(150, -1, rep, true, 2000, send_mw) & fpvos::AirPowerControl::kAskPower) != 0);
    CHECK(send_mw == 150);
    CHECK(cam.step(want, rep, air, true, false) == fpvos::kSetEv);
    // Older firmware (no Type 0x50 info at all): 200 mW still works
    fpvos::AirPowerControl old_pwr;
    ar8030::AirReport old_rep{};
    old_rep.count = 2;
    old_rep.power = 100;
    CHECK((old_pwr.step(200, -1, old_rep, true, 3000, send_mw) & fpvos::AirPowerControl::kAskPower) != 0);
    CHECK(send_mw == 200);
  }

  if (failed) return 1;
  std::printf("fpvos_regression_tests: ALL PASSED\n");
  return 0;
}
