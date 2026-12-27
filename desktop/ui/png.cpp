#include "png.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>

namespace kp::desk {
namespace {

using Bytes = std::vector<uint8_t>;

uint32_t crc(const uint8_t *p, size_t n) {
  static const std::array<uint32_t, 256> table = [] {
    std::array<uint32_t, 256> t{};
    for (uint32_t i = 0; i < 256; i++) {
      uint32_t c = i;
      for (int k = 0; k < 8; k++) c = c & 1 ? 0xedb88320u ^ c >> 1 : c >> 1;
      t[i] = c;
    }
    return t;
  }();
  uint32_t c = ~0u;
  for (size_t i = 0; i < n; i++) c = table[(c ^ p[i]) & 255] ^ c >> 8;
  return ~c;
}

void number(Bytes &out, uint32_t v) {
  for (int s = 24; s >= 0; s -= 8) out.push_back(static_cast<uint8_t>(v >> s));
}

void chunk(Bytes &out, const char *type, const Bytes &data) {
  number(out, static_cast<uint32_t>(data.size()));
  const size_t from = out.size();
  out.insert(out.end(), type, type + 4);
  out.insert(out.end(), data.begin(), data.end());
  number(out, crc(out.data() + from, out.size() - from));
}

// Deflate with the codes the format itself gives, and repeats found by a table of where each three bytes were last seen: a
// menu is flat colours, and comes down to a few hundredths. (RFC 1951; the lengths and distances of 3.2.5.)
class Deflate {
public:
  Bytes run(const Bytes &in) {
    bits(1, 1);  // the last block
    bits(1, 2);  // ... with the fixed codes
    std::vector<int64_t> last(1 << 15, -1);
    for (size_t i = 0; i < in.size();) {
      size_t best = 0, back = 0;
      if (i + 3 <= in.size()) {
        const uint32_t three = in[i] | in[i + 1] << 8 | in[i + 2] << 16;
        int64_t &seen = last[(three * 2654435761u) >> 17];
        if (seen >= 0 && i - static_cast<size_t>(seen) <= 32768) {
          const size_t from = static_cast<size_t>(seen), most = std::min<size_t>(258, in.size() - i);
          while (best < most && in[from + best] == in[i + best]) best++;
          back = i - from;
        }
        seen = static_cast<int64_t>(i);
      }
      if (best >= 4) {
        length(static_cast<int>(best));
        distance(static_cast<int>(back));
        i += best;
      } else {
        symbol(in[i++]);
      }
    }
    symbol(256);
    if (_n) _out.push_back(static_cast<uint8_t>(_held));
    return _out;
  }

private:
  void bits(uint32_t v, int n) {  // the lowest first
    _held |= v << _n;
    _n += n;
    while (_n >= 8) {
      _out.push_back(static_cast<uint8_t>(_held));
      _held >>= 8;
      _n -= 8;
    }
  }
  void code(uint32_t v, int n) {  // a code's highest bit first
    uint32_t turned = 0;
    for (int i = 0; i < n; i++) turned |= (v >> i & 1) << (n - 1 - i);
    bits(turned, n);
  }
  void symbol(int s) {
    if (s < 144) code(static_cast<uint32_t>(48 + s), 8);
    else if (s < 256) code(static_cast<uint32_t>(400 + s - 144), 9);
    else if (s < 280) code(static_cast<uint32_t>(s - 256), 7);
    else code(static_cast<uint32_t>(192 + s - 280), 8);
  }
  void length(int n) {
    if (n == 258) {
      symbol(285);
      return;
    }
    int s = 257, base = 3, extra = 0;
    while (n >= base + (1 << extra)) {
      base += 1 << extra;
      s++;
      extra = s < 265 ? 0 : (s - 261) / 4;
    }
    symbol(s);
    bits(static_cast<uint32_t>(n - base), extra);
  }
  void distance(int n) {
    int s = 0, base = 1, extra = 0;
    while (n >= base + (1 << extra)) {
      base += 1 << extra;
      s++;
      extra = s < 4 ? 0 : s / 2 - 1;
    }
    code(static_cast<uint32_t>(s), 5);
    bits(static_cast<uint32_t>(n - base), extra);
  }
  Bytes _out;
  uint32_t _held = 0;
  int _n = 0;
};

}  // namespace

Bytes png(const uint8_t *px, int width, int height, size_t stride, int channels) {
  const size_t w = static_cast<size_t>(width), n = static_cast<size_t>(channels), line = w * n;
  Bytes rows, now(line), above(line);
  rows.reserve((line + 1) * static_cast<size_t>(height));
  for (int y = 0; y < height; y++) {
    const uint8_t *s = px + static_cast<size_t>(y) * stride;
    for (size_t x = 0; x < w; x++, s += 4) {
      const unsigned a = s[3];
      for (size_t c = 0; c < n; c++)
        now[x * n + c] = n < 4 || c == 3 || a == 0 || a == 255
                             ? s[c]
                             : static_cast<uint8_t>(std::min(255u, (s[c] * 255u + a / 2) / a));
    }
    rows.push_back(2);  // each byte against the one above it
    for (size_t i = 0; i < line; i++) rows.push_back(static_cast<uint8_t>(now[i] - above[i]));
    std::swap(now, above);
  }
  uint32_t a = 1, b = 0;  // Adler-32
  for (const uint8_t v : rows) a = (a + v) % 65521, b = (b + a) % 65521;
  Bytes data = {0x78, 0x01};
  const Bytes packed = Deflate().run(rows);
  data.insert(data.end(), packed.begin(), packed.end());
  number(data, b << 16 | a);

  Bytes out = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'}, head;
  number(head, static_cast<uint32_t>(width));
  number(head, static_cast<uint32_t>(height));
  for (const int v : {8, channels == 4 ? 6 : 2, 0, 0, 0}) head.push_back(static_cast<uint8_t>(v));
  chunk(out, "IHDR", head);
  chunk(out, "IDAT", data);
  chunk(out, "IEND", {});
  return out;
}

bool write_png(const std::string &path, const uint8_t *px, int width, int height, size_t stride, int channels) {
  const Bytes data = png(px, width, height, stride, channels);
  std::ofstream f(std::filesystem::path(std::u8string(path.begin(), path.end())), std::ios::binary);
  f.write(reinterpret_cast<const char *>(data.data()), static_cast<std::streamsize>(data.size()));
  f.close();
  return f.good();
}

Bytes over_colour(const uint8_t *rgba, int width, int height, size_t stride, uint32_t rgb) {
  const std::vector<uint32_t> line(static_cast<size_t>(width), rgb | 0xff000000u);
  Bytes out;
  for (int y = 0; y < height; y++) {
    const Bytes row = over_picture(rgba + static_cast<size_t>(y) * stride, width, 1, stride,
                                   reinterpret_cast<const uint8_t *>(line.data()), 0);
    out.insert(out.end(), row.begin(), row.end());
  }
  return out;
}

Bytes over_picture(const uint8_t *rgba, int width, int height, size_t stride, const uint8_t *rgbx, size_t rgbx_stride) {
  Bytes out(static_cast<size_t>(width) * static_cast<size_t>(height) * 4);
  uint8_t *d = out.data();
  for (int y = 0; y < height; y++) {
    const uint8_t *s = rgba + static_cast<size_t>(y) * stride, *under = rgbx + static_cast<size_t>(y) * rgbx_stride;
    for (int x = 0; x < width; x++, s += 4, under += 4, d += 4) {
      for (int c = 0; c < 3; c++)
        d[c] = static_cast<uint8_t>(std::min(255, s[c] + (under[c] * (255 - s[3]) + 127) / 255));
      d[3] = 255;
    }
  }
  return out;
}

}  // namespace kp::desk
