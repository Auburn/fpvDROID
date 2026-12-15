// The fpvOS video stream cut into pictures (ar8030/stream.h), on a stream the test makes itself.
#include <cstdio>
#include <vector>

#include "stream.h"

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

}  // namespace

int main() {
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
