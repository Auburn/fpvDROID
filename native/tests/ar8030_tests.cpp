// The fpvOS video stream cut into pictures (ar8030/stream.h), on a stream the test makes itself.
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

#include "../fpvos/air_power.h"
#include "../fpvos/air_settings.h"
#include "../fpvos/commands.h"
#include "../fpvos/move_follow.h"
#include "../fpvos/own_id.h"
#include "../fpvos/video_modes.h"
#include "osd.h"
#include "stream.h"
#include "wide5.h"

namespace {

using Bytes = std::vector<uint8_t>;
int failures = 0;
#define CHECK(c) \
  do { \
    if (!(c)) std::printf("%s:%d: %s\n", __FILE__, __LINE__, #c), failures++; \
  } while (0)

void add(Bytes &s, const Bytes &unit) {
  s.insert(s.end(), {0, 0, 0, 1});
  s.insert(s.end(), unit.begin(), unit.end());
}
// The air unit's header: 55 bytes, here with a start code among them, as its stamps may have.
Bytes header(int picture) {
  Bytes h(55, 0x11);
  h[0] = 0x80;
  h[12] = picture & 0xff, h[13] = picture >> 8;
  h[20] = 0, h[21] = 0, h[22] = 1, h[23] = 0x02;
  return h;
}
Bytes slice(int type, bool first, uint8_t fill) {
  Bytes n(40, fill);
  n[0] = uint8_t(type << 1), n[1] = 1, n[2] = first ? 0x80 : 0x20;
  return n;
}

struct Picture {
  Bytes data;
  bool key;
};

std::vector<Picture> cut(const Bytes &s, size_t piece) {
  std::vector<Picture> out;
  ar8030::VideoStream v([&](const uint8_t *d, size_t n, bool key) { out.push_back({Bytes(d, d + n), key}); });
  for (size_t at = 0; at < s.size(); at += piece) v.push(s.data() + at, std::min(piece, s.size() - at));
  return out;
}

// When a moved air unit is followed (fpvos/move_follow.h): asked at every reply, 5.6 ms apart, a picture each 16.7 ms.
void following() {
  using namespace app::solo;
  // The air unit goes `goes` ms after the command (0: never), and no picture comes from `gap` to `gap_end`.
  const auto left_at = [](int goes, int gap = 0, int gap_end = 0) {
    double picture = 0;
    for (double t = 0; t < 10000; t += 5.634) {
      for (double p = picture + 16.7; p <= t && (!goes || p < goes); p += 16.7)
        if (p < gap || p >= gap_end) picture = p;
        else if (gap_end > t) break;
      const MoveNext n = move_next_step(int64_t(t), int64_t(t - picture));
      if (n == MoveNext::Leave) return int(t);
      if (n == MoveNext::Again) return -int(t);
    }
    return 0;
  };
  const int usual = left_at(600);
  CHECK(usual >= 780 && usual <= 820);  // (after it, and well inside the second the air unit waits for a reply)
  CHECK(left_at(1100) > 1100 && left_at(1100) < 1320);  // a slow one is waited for
  CHECK(left_at(0) <= -1800 && left_at(0) > -1820);     // not taken: said again, the channel kept
  CHECK(left_at(600, 100, 400) >= 780);                 // a gap in the picture early on does not send it off too soon
}

// Commands by name (fpvos/commands.h), against what the goggles send when they join.
void commands() {
  using kp::reply::Command;
  using kp::reply::command_of;
  const auto is = [](const char *name, int code, std::vector<uint8_t> payload) {
    Command c;
    return command_of(name, c) && c.code == code && c.payload == payload;
  };
  CHECK(is("width0", 0x24, {0}) && is("width5", 0x24, {5}));
  CHECK(is("idr1", 0x20, {1}) && is("power201", 0x22, {0xc9, 0}) && is("logs0", 0x42, {0}));
  CHECK(is("maxexp5000", 0x43, {0x88, 0x13, 0, 0}) && is("strips2", 0x44, {2}));
  CHECK(is("list5840", 0x29, {0x80, 0x1c, 0x59, 0}) && is("move5840", 0x21, {0, 0, 0x80, 0x1c, 0x59, 0}));
  CHECK(is("ev-10", 0x02, {0xf6, 0xff, 0xff, 0xff}) && is("focus1", 0x0E, {0, 1}) && is("focus2", 0x0E, {0, 2}));
  CHECK(is("awb-1", 0x05, {0xff, 0xff, 0xff, 0xff}) && is("dnr5", 0x1B, {5, 0, 0, 0}));
  CHECK(is("power4001", 0x22, {0xa1, 0x0f}));
  CHECK(is("hop5839", 0x21, {1, 0, 0x98, 0x18, 0x59, 0}));
  CHECK(is("list5740,5770", 0x29, {0xc0, 0x95, 0x57, 0, 0x50, 0x0b, 0x58, 0}));
  CHECK(is("res1920x1080x120", 0x08, {0, 0x80, 0x07, 0x38, 0x04, 120}));
  CHECK(is("format-confirmed", 0x0C, {}));
  Command c;
  for (const char *bad : {"", "format", "reset", "power0", "power4002", "width9", "res1920x1080", "evx", "power100x", "focus3"})
    CHECK(!command_of(bad, c));
  CHECK(command_of("res1920x1080x60", c) && kp::reply::air_message(1, c.code, c.payload).size() == 18);
}

// Telemetry parser (ar8030/osd.h), model-aware power (fpvos/air_power.h), video modes (fpvos/video_modes.h),
// and camera/encoder settings (fpvos/air_settings.h).
void test_telemetry_and_air_controls() {
  ar8030::Osd osd;
  // Type 4: version + low_setting=1, fine_power=true, p864=true
  {
    Bytes pkt(28, 0);
    pkt[0] = 0xFE, pkt[1] = 0xA5, pkt[3] = 1;
    const uint16_t len_field = uint16_t(16u << 4);
    pkt[4] = uint8_t(len_field), pkt[5] = uint8_t(len_field >> 8);
    pkt[2] = uint8_t(pkt[3] + pkt[4] + pkt[5]);
    pkt[6] = 4;
    pkt[7] = 'K', pkt[8] = 'A', pkt[10] = 0xC0u;
    pkt[21] = 1;
    osd.push(pkt.data(), pkt.size());
    CHECK(osd.air().versions == 1 && osd.air().low_setting == 1 && osd.air().fine_power && osd.air().p864);
  }
  // Type 0x50: multi-packet info with CRC-32C
  {
    const std::string body =
        "model=Ascent Lite+\nrun=1a2b\ncam_ctrl=rotate,ev,wb,wb_lock,sat,3dnr\nmaxexp=1\nantiflicker=1\npwr400=1\n"
        "strips=2/4\nmodes=1920x1080@60,1920x1080@120\n4x3=960x720@60\n";
    const uint16_t len_field = uint16_t((body.size() + 1u) << 4);
    Bytes pkt = {0xFE, 0xA5, 0, 2, uint8_t(len_field), uint8_t(len_field >> 8), 0x50};
    pkt[2] = uint8_t(pkt[3] + pkt[4] + pkt[5]);
    pkt.insert(pkt.end(), body.begin(), body.end());
    pkt.push_back(0);
    const uint32_t crc = ar8030::crc32c_raw(pkt.data(), pkt.size());
    for (int i = 0; i < 4; i++) pkt.push_back(uint8_t(crc >> (8 * i)));
    // Split across two pushes
    const size_t half = pkt.size() / 2;
    osd.push(pkt.data(), half);
    CHECK(osd.air().infos == 0);
    osd.push(pkt.data() + half, pkt.size() - half);
    const auto &a = osd.air();
    CHECK(a.infos == 1 && a.models == 1 && a.model == "Ascent Lite+" && a.run == 0x1a2bu);
    CHECK((a.has & ar8030::kCamRotate) && (a.has & ar8030::kCamWbLock) && !(a.has & ar8030::kCamScene));
    CHECK((a.has & ar8030::kAirMaxExp) && (a.has & ar8030::kAirFlicker) && (a.has & ar8030::kAirPwr400));
    CHECK(a.strips == 2 && a.strips_most == 4);
    CHECK(fpvos::video_modes_string(a) == "1920x1080@60,1920x1080@120,960x720@60");
  }
  // Model-aware power clamping & offering
  {
    CHECK(fpvos::air_power_clamp(500, "Ascent Lite", true, true) == 100);
    CHECK(fpvos::air_power_clamp(501, "BETAFPV P1 Air", true, true) == 201);
    CHECK(fpvos::air_power_clamp(4001, "GT Pro", true, true) == 4001);
    CHECK(fpvos::air_power_clamp(400, "Ascent Lite+", true, false) == 316);
    CHECK(fpvos::air_power_clamp(400, "Ascent Lite+", true, true) == 400);
    const auto gt = fpvos::air_power_offer("GT Pro", true, true);
    CHECK(!gt.empty() && gt.back() == 4000);
  }
  // AirSettingsState: capability gating, Rotate skipped when armed, re-sent on run change
  {
    fpvos::AirSettingsState st;
    std::array<int32_t, fpvos::kAirSetCount> want;
    want.fill(fpvos::kAirSetUnset);
    want[fpvos::kSetRotate] = 1;
    want[fpvos::kSetScene] = 2;   // unsupported by this air unit
    want[fpvos::kSetEv] = -7;
    want[fpvos::kSetWb] = -1;     // Lock current (supported via kCamWbLock)
    const fpvos::Id air_id{1, 2, 3, 4};
    ar8030::AirReport r = osd.air();
    // Before link: sets infos0
    ar8030::AirReport before = r;
    before.infos = 0;
    CHECK(st.step(want, before, air_id, false, false) == -1);
    // Armed: Rotate is skipped, EV is sent first, then WB
    CHECK(st.step(want, r, air_id, true, true) == fpvos::kSetEv);
    CHECK(st.step(want, r, air_id, true, true) == fpvos::kSetWb);
    CHECK(st.step(want, r, air_id, true, true) == -1);  // Scene unsupported, Rotate blocked while armed
    // Disarmed: Rotate is now sent
    CHECK(st.step(want, r, air_id, true, false) == fpvos::kSetRotate);
    CHECK(st.step(want, r, air_id, true, false) == -1);
    // Reboot (run changes): EV & WB re-sent, Rotate preserved
    r.run = 0x9999u;
    CHECK(st.step(want, r, air_id, true, false) == fpvos::kSetEv);
    CHECK(st.step(want, r, air_id, true, false) == fpvos::kSetWb);
    CHECK(st.step(want, r, air_id, true, false) == -1);
  }
}

// The replies built from nothing (fpvos/own_id.h, waveform.h). The hashes are of bits that agreed with the goggles' own
// recorded replies (2026-12-28), made with a receiver ID of the test's own; the recordings are not in the repository.
void test_replies() {
  CHECK(kp::reply::crc16(reinterpret_cast<const uint8_t *>("123456789"), 9) == 0x31C3);
  CHECK(kp::reply::channel_index(5839) == 15 && kp::reply::channel_index(5805) == 25 && kp::reply::channel_index(5475) == 16);
  const kp::reply::Identity us = {1, 2, 3, 4};
  const kp::reply::Tables T{kp::reply::training_id({1, 2, 4, 8}), -1};
  CHECK(T.training == 15);
  uint32_t x = 2166136261u;
  const auto add = [&](const kp::reply::Bits &replies) {
    for (const auto &r : replies) {
      CHECK(r.size() == 3024);
      for (uint8_t b : r) x = (x ^ b) * 16777619u;
    }
  };
  const kp::reply::Pairing join = kp::reply::pairing(false, us, 5839), bind = kp::reply::pairing(true, us, 5839);
  CHECK(join.replies.size() == 22 && join.at.size() == 37 && bind.replies.size() == 21 && bind.at.size() == 22);
  add(join.replies);
  add(bind.replies);
  const kp::reply::Bits plain = kp::reply::plain_replies(T, us, 5839);
  CHECK(plain.size() == kp::reply::kPlaces);
  add(plain);
  CHECK(x == 0x50a1c0c2u);
  if (x != 0x50a1c0c2u) std::printf("replies: %08x\n", x);
  CHECK(!kp::reply::burst_of(plain[0], T.training).empty());
  std::vector<uint8_t> frames;
  CHECK(kp::reply::put_bind(T, us, 5839, -10e6, 15374, frames) && frames.size() == 22 * 15374);
}

// The ground's packets (fpvos/packet.h), against the radio firmware's own example and what the goggles send.
void test_packets() {
  using namespace kp::packet;
  // (Open8030, docs/wireless-protocol.md: a report alone from 01 02 03 04, not logged in, channel 2)
  const Bytes example = {0,    0x18, 0,    0,    0,    0x58, 0, 0xcd, 0xd6, 0, 0, 0x10, 0, 0x10, 0,
                         0xa0, 0xfc, 0x21, 0x02, 0x40, 0,    1, 2,    3,    4, 0, 0,    0, 0};
  Read r;
  CHECK(read(example.data(), example.size(), r));
  CHECK(r.report.state == 1 && r.report.channel == 2 && r.report.ground == Identity({1, 2, 3, 4}) && r.port == -1 && r.payload.empty());
  const Bytes same = packet_of(0, r.report);
  CHECK(same.size() == example.size() && std::equal(same.begin() + 5, same.begin() + 13, example.begin() + 5));  // (its header)
  CHECK(radio_width(20) == Bytes({0x4a, 9, 1, 0x46, 4}) && radio_width(10) == Bytes({0x4a, 9, 1, 0x41, 3}) && radio_width(7).empty());
  CHECK(login_ack() == Bytes({0x4a, 4, 1, 0x4f, 0}));
  Report mine;
  mine.ground = {9, 8, 7, 6}, mine.channel = 25;
  const Bytes said(60, 0xa7);  // (longer than 18 bytes)
  const Bytes p = packet_of(300, mine, said, kRadioPort);
  CHECK(read(p.data(), p.size(), r) && r.sequence == 44 && r.port == kRadioPort && r.payload == said && r.report.channel == 25 &&
        r.report.ground == mine.ground && r.report.state == 2);
  int kept = 0;
  for (size_t i = 0; i < 33 * 8; i++) {  // any one bit wrong ahead of the payload: thrown away
    Bytes q = p;
    q[i / 8] ^= uint8_t(1 << i % 8);
    kept += i >= 36 && i < 40 ? 0 : read(q.data(), q.size(), r);  // (the lead's number is the radio's own: not checked)
  }
  CHECK(kept == 0);
  CHECK(!read(p.data(), 20, r));
}

// The 5 MHz link's faster rates: a packet made here, coded, and read back as the receiver would.
// (the made-up blocks show that the two directions agree, not that the air unit sends them so)
void test_wide5() {
  CHECK(!ar8030::Wide5::known(8, 40) && !ar8030::Wide5::known(3, 10) && !ar8030::Wide5::known(10, 20));
  const auto crc = [](const uint8_t *p, size_t n) {
    uint16_t c = 0;
    while (n--) {
      c = uint16_t(c ^ (*p++ << 8));
      for (int i = 0; i < 8; i++) c = uint16_t((c << 1) ^ (c & 0x8000 ? 0x1021 : 0));
    }
    return c;
  };
  for (const auto &[width, mcs] : std::initializer_list<std::pair<int, int>>{
           {5, 3}, {5, 5}, {5, 6}, {5, 8}, {5, 10}, {10, 6}, {10, 8}, {10, 10}, {20, 6}, {20, 8}}) {
    CHECK(ar8030::Wide5::known(mcs, width));
    const ar8030::Wide5 rate(mcs, width);
    CHECK(rate.data_bytes() <= ar8030::Wide5::kMostData && rate.words == 2 * rate.bits * width / 5);
    for (int s = 0; width == 5 && s < ar8030::Wide5::kSymbols; s++) {  // data tones and pilots: no tone taken twice
      std::vector<int> taken(432);
      for (int i = 0; i < ar8030::Wide5::kTones; i++) taken[rate.tones[size_t(s * ar8030::Wide5::kTones + i)]]++;
      for (int i = 0; i < ar8030::Wide5::kPilots; i++) taken[rate.pilots[size_t(s * ar8030::Wide5::kPilots + i)]]++;
      int most = 0;
      for (const int n : taken) most = most > n ? most : n;
      CHECK(most == 1);
    }
    // what is sent fills the block
    CHECK(rate.encode(0, Bytes(size_t(rate.data_bytes()))).size() == size_t(rate.places()));
    // a MAC packet: a camera message of 3 bytes (port 3) and video (port 4), after a control message of 5 bytes
    const size_t video = rate.part_bytes() - 100;
    Bytes mac = {0x58, 0, 0, 0, 77, 0, 5, 2};
    for (const auto &[size, port] : {std::pair<size_t, int>{3, 3}, {video, 4}}) {
      const uint32_t said = uint32_t(size << 12 | size_t(port));
      for (int b = 0; b < 4; b++) mac.push_back(uint8_t(said >> (8 * b)));
    }
    mac.insert(mac.end(), {1, 2, 3, 4, 5, 0, 0, 0});
    mac.insert(mac.end(), {0xfe, 0xa5, 9});
    for (size_t i = 0; i < video; i++) mac.push_back(uint8_t(i * 7 + mcs));
    const size_t part = size_t(rate.part_bytes()), parts = size_t(rate.data_bytes()) / part;
    Bytes data;
    for (size_t k = 0, at = 0; k < parts; k++) {
      Bytes one = {uint8_t(mac.size() >> 8), uint8_t(mac.size()), 0, 0x10, 0};
      for (size_t i = 0; i < part - 7; i++, at++) one.push_back(at < mac.size() ? mac[at] : 0);
      const uint16_t c = crc(one.data(), one.size());
      one.push_back(uint8_t(c >> 8)), one.push_back(uint8_t(c));
      data.insert(data.end(), one.begin(), one.end());
    }
    for (int half = 0; half < 2; half++) {
      const std::vector<uint8_t> sent = rate.encode(half, data);
      std::vector<int8_t> soft(sent.size());
      for (size_t i = 0; i < sent.size(); i++) soft[i] = sent[i] ? 40 : -40;
      for (size_t i = 0; i < soft.size(); i += 211) soft[i] = int8_t(-soft[i] / 2);  // some bits wrong
      auto got = std::make_unique<ar8030::Wide5::Packet>();
      int fixed = 0;
      CHECK(rate.decode(half, soft.data(), *got, &fixed) == 0 && got->ok && fixed > 0);
      CHECK(got->sequence == 77 && got->count == 2);
      if (got->count != 2) continue;
      CHECK(got->parts[0].port == 3 && got->parts[0].size == 3 && got->data[got->parts[0].at] == 0xfe);
      CHECK(got->parts[1].port == 4 && got->parts[1].size == video &&
            !std::memcmp(&got->data[got->parts[1].at], &mac[mac.size() - video], video));
      CHECK(rate.decode(half ^ 1, soft.data(), *got) != 0 && !got->ok);  // the other block's scrambling
      uint32_t seed = 1;
      for (int8_t &v : soft) v = (seed = seed * 1103515245 + 12345) >> 30 & 1 ? 40 : -40;
      CHECK(rate.decode(half, soft.data(), *got) == rate.words && !got->ok);  // noise
      for (int8_t &v : soft) v = 0;
      CHECK(rate.decode(half, soft.data(), *got) == rate.words && !got->ok);  // nothing at all
    }
  }
}

}  // namespace

int main() {
  test_packets();
  test_wide5();
  commands();
  test_telemetry_and_air_controls();
  test_replies();
  following();
  Bytes s(100, 0x55);  // the end of a unit that began before
  add(s, header(1));
  const Bytes vps{32 << 1, 1, 0x0c}, idr_a = slice(19, true, 0xa1), idr_b = slice(19, false, 0xa2);
  const Bytes p_a = slice(1, true, 0xb1), p_b = slice(1, false, 0xb2);
  add(s, vps), add(s, header(1)), add(s, idr_a), add(s, header(1)), add(s, idr_b);
  add(s, header(2)), add(s, p_a), add(s, header(2)), add(s, p_b);
  add(s, header(3)), add(s, p_a);
  add(s, header(4)), add(s, p_a);  // (ends picture 3)

  Bytes first, second;
  add(first, vps), add(first, idr_a), add(first, idr_b);
  add(second, p_a), add(second, p_b);
  // however the stream is cut on its way
  for (size_t piece : {size_t(1), size_t(7), size_t(64), s.size()}) {
    const auto got = cut(s, piece);
    CHECK(got.size() == 3);
    if (got.size() != 3) continue;
    CHECK(got[0].data == first && got[0].key);
    CHECK(got[1].data == second && !got[1].key);
  }
  {  // records that check themselves: whole, a byte wrong, a piece missing
    const auto record = [&](int counter, const Bytes &pay) {
      Bytes h(48, 0x11);
      h[0] = 0x80, h[31] = 6, h[42] = 6, h[43] = 2;
      for (int i = 0; i < 4; i++) h[4 + i] = uint8_t(pay.size() >> (8 * i));
      h[12] = uint8_t(counter), h[13] = uint8_t(counter >> 8);
      uint32_t x = 0;
      for (size_t i = 0; i < pay.size(); i++) x ^= uint32_t(pay[i]) << (i < (pay.size() & ~size_t(3)) ? 8 * (i & 3) : 0);
      for (int i = 0; i < 4; i++) h[44 + i] = uint8_t(x >> (8 * i));
      unsigned sum = 0;
      for (int i = 2; i < 42; i++) sum += h[i];
      h[1] = uint8_t(sum);
      Bytes r{0, 0, 1};
      r.insert(r.end(), h.begin(), h.end());
      r.insert(r.end(), pay.begin(), pay.end());
      for (uint8_t b : {0xee, 0x29, 0x55, 0x9f}) r.push_back(b);
      return r;
    };
    const auto pay = [&](const Bytes &nal) {
      Bytes p;
      add(p, nal);
      return p;
    };
    const auto judged = [&](int spoil) {
      Bytes t;
      for (int c = 1; c <= 5; c++) {
        Bytes r = record(c, pay(slice(1, true, 0xc0 + c)));
        if (c == 2 && spoil == 1) r[r.size() - 6] ^= 1;
        if (c == 2 && spoil == 2) r.erase(r.end() - 9, r.end() - 6);
        t.insert(t.end(), r.begin(), r.end());
      }
      ar8030::VideoStream v([](const uint8_t *, size_t, bool) {});
      v.push(t.data(), t.size());
      return std::pair<uint64_t, uint64_t>{v.records, v.bad_records};
    };
    CHECK(judged(0).first >= 3 && judged(0).second == 0);
    CHECK(judged(1).second == 1);
    CHECK(judged(2).second == 1);
  }
  std::printf(failures ? "%d failures\n" : "ok\n", failures);
  return failures != 0;
}
