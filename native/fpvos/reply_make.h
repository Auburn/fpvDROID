// SPDX-License-Identifier: GPL-2.0-or-later
//
// A reply the app sends an air unit, made from nothing but what it says and whom it is for: no recording of any reply.
//   1. its packet (packet.h): the ground's report, and a message if there is one;
//   2. the 3024 bits of the reply: the header (header.h), the packet and its check, whitened, and the code's parity;
//   3. the radio signal of those bits (waveform.h);
//   4. the 802.11n frame body whose air signal imitates that signal (least squares for the tones, then a Viterbi pass).
// Portable C++ (no x86-only code). Slow steps (3, 4) take a while: call from a thread of their own.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <future>
#include <mutex>
#include <map>
#include <string>
#include <vector>

#include "../ar8030/ldpc.h"
#include "header.h"
#include "packet.h"
#include "waveform.h"

namespace kp::reply {

using cd = std::complex<double>;
constexpr double kPi = 3.14159265358979323846;

// ---------------------------------------------------------------- the message ----
inline std::vector<uint8_t> crc32c(const std::vector<uint8_t> &f) {
  uint32_t c = 0;
  for (uint8_t b : f) {
    c ^= b;
    for (int i = 0; i < 8; i++) c = (c & 1) ? (c >> 1) ^ 0x82F63B78u : c >> 1;
  }
  return {uint8_t(c), uint8_t(c >> 8), uint8_t(c >> 16), uint8_t(c >> 24)};
}

// FE A5, check, sequence, length, command, payload, 0, CRC-32C (as native/ar8030/link.cpp's).
inline std::vector<uint8_t> air_message(int seq, int command, const std::vector<uint8_t> &payload) {
  const unsigned n = unsigned(payload.size() + 1) << 4;
  std::vector<uint8_t> f = {0xFE, 0xA5, uint8_t((seq + (n & 0xFF) + (n >> 8)) & 0xFF), uint8_t(seq), uint8_t(n & 0xFF),
                            uint8_t(n >> 8), uint8_t(command)};
  f.insert(f.end(), payload.begin(), payload.end());
  f.push_back(0);
  const std::vector<uint8_t> c = crc32c(f);
  f.insert(f.end(), c.begin(), c.end());
  return f;
}

// The 800 message bits of a reply: the message bytes, then zeros to 100 bytes, most significant bit first.
inline std::vector<uint8_t> message_bits(const std::vector<uint8_t> &message) {
  std::vector<uint8_t> bits(800, 0);
  for (size_t i = 0; i < message.size() && i < 100; i++)
    for (int k = 0; k < 8; k++) bits[i * 8 + k] = (message[i] >> (7 - k)) & 1;
  return bits;
}

// ---------------------------------------------------------------- what every reply needs ----
struct Tables {
  int training = -1;  // the air unit's training id (training_id); -1: not heard yet, nothing can be built
  int ask_mcs = -1;   // a rate above 6 to ask the air unit for (join_control), or -1
};
// The XOR of the address's four bytes: all that the training symbols depend on.
inline int training_id(const packet::Identity &air) { return air[0] ^ air[1] ^ air[2] ^ air[3]; }

// Where the frames' tones must reproduce the signal (Hz from the adapter's channel), and how far the reply's centre is
// from it for a channel 4 MHz below the reply (FrameMaker).
constexpr double kBandLow = -7677001.953125, kBandHigh = -4467773.4375, kBandOff = -10e6;

// The link's replies go out under kPlaces sequence numbers, one for each place in a join (join_control).
constexpr int kFirstSequence = 33;
constexpr size_t kPlaces = 82;
inline int sequence_of(size_t place) { return kFirstSequence + int(place % kPlaces); }

// The radio's own number of a channel (from the air unit's log); -1: not one.
inline int channel_index(int mhz) {
  static constexpr int kMhz[] = {5475, 5510, 5545, 5580, 5620, 5660, 5695, 5740, 5770, 5805, 5878};
  if (mhz == 5839) return 15;
  for (int i = 0; i < 11; i++)
    if (mhz == kMhz[i]) return 16 + i;
  return -1;
}

// ---------------------------------------------------------------- 2: the reply's bits ----
inline uint16_t crc16(const uint8_t *p, size_t n) {  // CCITT, from 0
  uint16_t c = 0;
  for (size_t i = 0; i < n; i++) {
    c ^= uint16_t(p[i] << 8);
    for (int k = 0; k < 8; k++) c = uint16_t((c & 0x8000) ? (c << 1) ^ 0x1021 : c << 1);
  }
  return c;
}

inline std::vector<uint8_t> parity_of(const uint8_t *info, int z) {
  constexpr int Z = ar8030::Code::kZ, R = ar8030::Code::kRows;
  const ar8030::Code::Rows rows = ar8030::Code::base(false);
  std::vector<uint8_t> s(size_t(R * z), 0), p(size_t(R * z), 0);
  for (int r = 0; r < R; r++)
    for (const auto &e : rows[size_t(r)]) {
      const int column = e.col / Z, shift = e.shift * z / Z;
      if (column >= R) continue;  // (a parity column)
      for (int i = 0; i < z; i++) {
        const int q = column * z + (i + shift) % z;
        s[size_t(r * z + i)] ^= (info[q / 8] >> (7 - q % 8)) & 1;
      }
    }
  for (int i = 0; i < z; i++)
    for (int r = 0; r < R; r++) p[size_t(i)] ^= s[size_t(r * z + i)];
  for (int i = 0; i < z; i++) p[size_t(z + i)] = s[size_t(i)] ^ p[size_t((i + 7 * z / Z) % z)];
  for (int r = 1; r < R - 1; r++)
    for (int i = 0; i < z; i++)
      p[size_t((r + 1) * z + i)] = s[size_t(r * z + i)] ^ p[size_t(r * z + i)] ^ (r == 5 ? p[size_t(i)] : 0);
  return p;
}

// ---------------------------------------------------------------- a reply from nothing recorded ----
// A full-rate reply is 144 bytes, coded (802.16e rate 1/2, z = 96, no scrambler) into 2304 bits with fixed places.
// A packet in its block of `size` bytes (zeros, then a CRC-16 of all before it in the last two), as bits, whitened:
// the code's data bits as they go on air. The parity bits (blocks of `size` * 8 / 12) go on air turned over.
inline bool code_word(const std::vector<uint8_t> &packet, size_t size, std::vector<uint8_t> &data, std::vector<uint8_t> &parity) {
  if (packet.empty() || packet.size() + 2 > size) return false;
  std::vector<uint8_t> b(size, 0), sent(size, 0);
  std::copy(packet.begin(), packet.end(), b.begin());
  const uint16_t all = crc16(b.data(), size - 2);
  b[size - 2] = uint8_t(all >> 8), b[size - 1] = uint8_t(all);
  const std::vector<uint8_t> white = wave::white(size * 8);
  data.assign(size * 8, 0);
  for (size_t i = 0; i < size * 8; i++) {
    data[i] = uint8_t(((b[i / 8] >> (7 - i % 8)) & 1) ^ white[i]);
    sent[i / 8] |= uint8_t(data[i] << (7 - i % 8));
  }
  parity = parity_of(sent.data(), int(size * 8 / 12));
  for (uint8_t &v : parity) v ^= 1;
  return true;
}

// ---------------------------------------------------------------- the link's replies ----
// What the frame headers of a link's replies say, by their place in the run of them: nothing at first, then MCS 3, 5 and
// 6 asked for in turn, each three times and then confirmed. (The schedule of the goggles' own join.)
// `top` (or -1): a faster rate still, asked for once 6 has been, by the last ten, which come round again and again.
inline constexpr size_t kLastPlace = 81;
inline header::Control join_control(size_t place, int top = -1) {
  if (top > 6 && place >= 72) return header::rate(top, place < 76);
  if (place == 0 || place == 2 || place == 10 || place == 16 || place == 20) return header::rate(-1, false);
  if (place < 29) return header::none();
  if (place < 50) return header::rate(3, place < 32);
  if (place < 68) return header::rate(5, place < 53);
  return header::rate(6, place < 71);
}

// The 3024 bits of a link's reply. A packet the air unit would throw away is not made. `place`: in the run of replies
// (join_control).
inline std::vector<uint8_t> bits_of_packet(const Tables &T, const std::vector<uint8_t> &p, size_t place,
                                           const header::Control *control = nullptr) {
  packet::Read check;
  std::vector<uint8_t> data, parity;
  if (!packet::read(p.data(), p.size(), check) || !code_word(p, 144, data, parity)) return {};
  std::vector<uint8_t> out(wave::kBits, 0);
  const std::vector<uint8_t> h = header::bits(p[4] >> 4, control ? *control : join_control(place, T.ask_mcs));
  std::copy(h.begin(), h.end(), out.begin());
  for (size_t i = 0; i < 2304; i++) out[wave::kFull[i]] = i < 1152 ? data[i] : parity[i - 1152];
  return out;
}

// ---------------------------------------------------------------- pairing ----
// The reply an air unit takes while it has no link: 72 bytes of the same code with blocks of 48, each data position of
// symbols 2..13 sent on two tones.
inline void pairing_tones(int position, int &first, int &second) {
  constexpr int kPilot[3][2] = {{2, 1}, {8, 7}, {5, 4}};
  const int symbol = 2 + position / 96, n = position % 96;
  const auto tone = [&](int rank) {  // the rank-th tone of the symbol that is no pilot
    const int half = rank / 96, skip = kPilot[(symbol - 2) % 3][half];
    int left = rank % 96, t = 0;
    for (;; t++)
      if (t % 9 != skip && left-- == 0) break;
    return symbol * 216 + half * 108 + t;
  };
  first = tone(n), second = tone(n + 96);
}

inline std::vector<uint8_t> bits_of_pairing(const std::vector<uint8_t> &p, const header::Control &control) {
  packet::Read check;
  std::vector<uint8_t> data, parity;
  if (!packet::read(p.data(), p.size(), check) || !code_word(p, 72, data, parity)) return {};
  std::vector<uint8_t> out(wave::kBits, 0);
  const std::vector<uint8_t> h = header::bits(p[4] >> 4, control, true);
  std::copy(h.begin(), h.end(), out.begin());
  for (int c = 0; c < 1152; c++) {
    int first, second;
    pairing_tones(wave::kPair[c], first, second);
    out[size_t(first)] = out[size_t(second)] = c < 576 ? data[size_t(c)] : parity[size_t(c - 576)];
  }
  return out;
}

// ---------------------------------------------------------------- FFT ----
class Fft {
 public:
  explicit Fft(size_t n) : _n(n) {
    if ((n & (n - 1)) == 0) {
      _pow2 = true;
    } else {
      _m = 1;
      while (_m < 2 * n - 1) _m <<= 1;
      _chirp.resize(n);
      for (size_t k = 0; k < n; k++) {
        const double a = kPi * double((k * k) % (2 * n)) / double(n);
        _chirp[k] = cd(std::cos(a), -std::sin(a));
      }
      std::vector<cd> b(_m, cd(0, 0));
      b[0] = std::conj(_chirp[0]);
      for (size_t k = 1; k < n; k++) b[k] = b[_m - k] = std::conj(_chirp[k]);
      _fb = b;
      radix2(_fb, false);
    }
  }
  size_t size() const { return _n; }
  void forward(std::vector<cd> &x) const { run(x, false); }
  void inverse(std::vector<cd> &x) const {
    run(x, true);
    const double s = 1.0 / double(_n);
    for (cd &v : x) v *= s;
  }

 private:
  static void radix2(std::vector<cd> &a, bool inv) {
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; i++) {
      size_t bit = n >> 1;
      for (; j & bit; bit >>= 1) j ^= bit;
      j ^= bit;
      if (i < j) std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
      const double ang = 2 * kPi / double(len) * (inv ? 1 : -1);
      const cd w(std::cos(ang), std::sin(ang));
      for (size_t i = 0; i < n; i += len) {
        cd wk(1, 0);
        for (size_t k = 0; k < len / 2; k++) {
          const cd u = a[i + k], v = a[i + k + len / 2] * wk;
          a[i + k] = u + v, a[i + k + len / 2] = u - v;
          wk *= w;
        }
      }
    }
  }
  void run(std::vector<cd> &x, bool inv) const {
    if (_pow2) return radix2(x, inv);
    if (inv)  // the inverse by conjugation
      for (cd &v : x) v = std::conj(v);
    std::vector<cd> a(_m, cd(0, 0));
    for (size_t k = 0; k < _n; k++) a[k] = x[k] * _chirp[k];
    radix2(a, false);
    for (size_t k = 0; k < _m; k++) a[k] *= _fb[k];
    radix2(a, true);
    const double s = 1.0 / double(_m);
    for (size_t k = 0; k < _n; k++) x[k] = a[k] * s * _chirp[k];
    if (inv)
      for (cd &v : x) v = std::conj(v);
  }
  size_t _n, _m = 0;
  bool _pow2 = false;
  std::vector<cd> _chirp, _fb;
};

// ---------------------------------------------------------------- 3: the burst ----
inline double bessel_i0(double x) {
  double sum = 1, term = 1;
  for (int k = 1; k < 60; k++) {
    term *= (x / (2 * k)) * (x / (2 * k));
    sum += term;
  }
  return sum;
}

// scipy.signal.resample_poly(x, up, down, window=("kaiser", 8.0)), the part the burst needs.
inline std::vector<cd> resample_poly(const std::vector<cd> &x, int up, int down) {
  const int mx = std::max(up, down), half = 10 * mx, taps = 2 * half + 1;
  const double fc = 1.0 / mx, beta = 8.0, i0b = bessel_i0(beta);
  std::vector<double> h(static_cast<size_t>(taps), 0.0);
  double sum = 0;
  for (int i = 0; i < taps; i++) {
    const double m = i - half, a = kPi * fc * m;
    const double sinc = m == 0 ? 1.0 : std::sin(a) / a;
    const double r = 2.0 * i / (taps - 1) - 1.0;
    const double win = bessel_i0(beta * std::sqrt(std::max(0.0, 1 - r * r))) / i0b;
    h[size_t(i)] = fc * sinc * win;
    sum += h[size_t(i)];
  }
  for (double &v : h) v = v / sum * up;
  const size_t outn = (x.size() * size_t(up) + size_t(down) - 1) / size_t(down);
  std::vector<cd> y(outn, cd(0, 0));
  for (size_t n = 0; n < outn; n++) {
    const long t = long(n) * down;  // in the upsampled grid; the filter is centred on `half`
    const long khi = (t + half) / up;
    long klo = t - half <= 0 ? 0 : (t - half + up - 1) / up;
    cd acc(0, 0);
    for (long k = klo; k <= khi && k < long(x.size()); k++) acc += x[size_t(k)] * h[size_t(t - k * up + half)];
    y[n] = acc;
  }
  return y;
}

// The reply's signal as the frame maker takes it: kBurst samples at 20 MS/s, at its place in the adapter's channel.
constexpr size_t kBurst = 34000;
inline std::vector<cd> burst_of(const std::vector<uint8_t> &bits, int training) {
  if (bits.size() != size_t(wave::kBits) || training < 0) return {};
  const std::vector<cd> up = resample_poly(wave::signal(bits, training), 25, 7);
  std::vector<cd> out(kBurst);
  for (size_t n = 0; n < kBurst; n++) {  // (5 samples of 20 MS/s in 17 turns of the 5.923 MHz below)
    const double a = -2 * kPi * double((5923 * ((700 + n) % 20000)) % 20000) / 20000;
    out[n] = up[700 + n] * cd(std::cos(a), std::sin(a));
  }
  return out;
}

// ---------------------------------------------------------------- 4: the frame body ----
class FrameMaker {
 public:
  FrameMaker(double lo, double hi, double off) : _lo(lo), _hi(hi), _off(off) {
    for (int i = 0, k = -28; k <= 28; k++)
      if (k) _used[i++] = k;
    for (int i = 0; i < 56; i++) {
      _bins[i] = (_used[i] + 64) % 64;
      _pilot[i] = _used[i] == -21 || _used[i] == -7 || _used[i] == 7 || _used[i] == 21;
    }
    for (int k = 0; k < kNcbps; k++) {
      const int i = 24 * (k % 13) + k / 13;
      _perm[k] = 3 * (i / 3) + (i + kNcbps - (13 * i) / kNcbps) % 3;
    }
    const int G[2] = {0133, 0171};
    for (int s = 0; s < 128; s++)
      for (int g = 0; g < 2; g++) _outbit[s][g] = __builtin_parity(unsigned(s & G[g]));
  }

  // What a 20 MHz frame with this body puts on air inside the reply's band: the signal make() was given, as near as the
  // frame reaches it (20 MS/s, at the same frequencies). For turning a ready body into a narrowband one (narrow.h).
  std::vector<cd> air(const uint8_t *body, size_t n) const {
    const size_t nbytes = n + 28, ns = (nbytes * 8 + 22 + kNdbps - 1) / kNdbps, wanted = ns - 2;
    std::vector<uint8_t> psdu(kHeader, kHeader + 24);
    psdu.insert(psdu.end(), body, body + n);
    uint32_t crc = 0xffffffffu;
    for (uint8_t byte : psdu) {
      crc ^= byte;
      for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1)));
    }
    for (int k = 0; k < 4; k++) psdu.push_back(uint8_t(~crc >> (8 * k)));
    const std::vector<uint8_t> seq = scrambler(ns * kNdbps);
    std::vector<uint8_t> bits(ns * kNdbps, 0);
    for (size_t i = 0; i < nbytes; i++)
      for (int k = 0; k < 8; k++) bits[16 + i * 8 + size_t(k)] = (psdu[i] >> k) & 1;
    for (size_t i = 0; i < bits.size(); i++) bits[i] ^= seq[i];
    for (size_t i = 16 + nbytes * 8; i < 16 + nbytes * 8 + 6 && i < bits.size(); i++) bits[i] = 0;  // the tail
    std::vector<cd> P(ns * 56, cd(0, 0)), pilots = pilots_of(ns);
    const std::vector<cd> X = tones_of(bits, pilots, 1.0, ns);
    std::vector<cd> y(ns * kSym), g(64);
    Fft f64(64);
    for (size_t s = 0; s < ns; s++) {
      std::fill(g.begin(), g.end(), cd(0, 0));
      for (int i = 0; i < 56; i++) g[size_t(_bins[i])] = X[s * 56 + size_t(i)];
      f64.inverse(g);
      for (int i = 0; i < 64; i++) g[size_t(i)] *= 8;
      for (int i = 0; i < kCp; i++) y[s * kSym + size_t(i)] = g[size_t(64 - kCp + i)];
      for (int i = 0; i < 64; i++) y[s * kSym + size_t(kCp + i)] = g[size_t(i)];
    }
    Fft ff(y.size());
    ff.forward(y);
    for (size_t k = 0; k < y.size(); k++)
      if (!in_band(freq(k, y.size(), kFs))) y[k] = 0;
    ff.inverse(y);
    y.resize(wanted * kSym);
    for (size_t i = 0; i < y.size(); i++) {  // back to the signal's own frequencies
      const double a = 2 * kPi * _off * double(i) / kFs;
      y[i] *= cd(std::cos(a), std::sin(a));
    }
    return y;
  }

  // The body (15374 bytes for a 34000-sample burst); `error_db`: how far the frame's air signal is from the burst.
  //
  // The tones wanted are the least squares answer: those whose signal, through the band, is nearest the burst. A symbol
  // later is the same sum 72 samples later, so with a transform over the symbols (kRound of them, as a circle) the sum
  // falls apart into kRound small ones, each of the 52 data tones against the few frequencies of the band that belong to
  // it. Their answers are matrices that are the same for every frame, worked out once (prepare).
  std::vector<uint8_t> make(const std::vector<cd> &burst, double *error_db = nullptr) const {
    const size_t wanted = burst.size() / kSym, ns = wanted + 2;
    if (!wanted || ns > kRound) return {};
    std::call_once(_once, [this] { prepare(); });
    const std::vector<cd> P = pilots_of(ns);
    // the burst's spectrum in the band, at a mean power of 1
    std::vector<cd> t(kRound * kSym, cd(0, 0));
    for (size_t n = 0; n < wanted * kSym; n++) {
      const double a = -2 * kPi * _off * double(n) / kFs;
      t[n] = burst[n] * cd(std::cos(a), std::sin(a));
    }
    std::vector<cf> want = band_of(t);
    double power = 0;
    for (const cf &v : want) power += std::norm(v);
    power /= double(kRound * kSym) * double(wanted * kSym);
    if (!(power > 0)) return {};
    for (cf &v : want) v *= float(1 / std::sqrt(power));
    // The data tones: those for the burst, less those that undo the pilots, whose size is the frame's own.
    const std::vector<cd> plain = nearest(want, ns), undo = nearest(spectrum(P, ns), ns);
    double amp = 1.0;
    std::vector<cd> Xc(ns * 56);
    for (int round = 0; round < 4; round++) {
      double sum = 0;
      size_t cnt = 0;
      for (size_t i = 0; i < Xc.size(); i++) {
        Xc[i] = plain[i] - amp * undo[i] + amp * P[i];
        if (_w[i % 56] > 0.5 && !_pilot[i % 56]) sum += std::norm(Xc[i]), cnt++;
      }
      if (round < 3) amp = std::sqrt(sum / double(cnt)) / 0.75;
    }
    // the bits: soft values, Viterbi, and back to tones
    const size_t nbytes = (ns * kNdbps - 22) / 8;
    const std::vector<uint8_t> seq = scrambler(ns * kNdbps);
    std::vector<int> known;
    {
      std::vector<uint8_t> fixed(16, 0);
      for (uint8_t byte : kHeader)
        for (int k = 0; k < 8; k++) fixed.push_back((byte >> k) & 1);
      for (size_t i = 0; i < fixed.size(); i++) known.push_back(fixed[i] ^ seq[i]);
    }
    double best_err = 1e300;
    std::vector<uint8_t> best_bits;
    for (const double scale : _scales) {
      const double alpha = amp * 0.75 / scale;
      const std::vector<uint8_t> bits = bits_near(Xc, alpha, wanted, ns, known);
      double err = 0;
      if (_scales.size() > 1 || error_db) {
        const std::vector<cf> air = spectrum(tones_of(bits, P, alpha, ns), ns);
        double num = 0, den = 0;
        for (size_t i = 0; i < air.size(); i++) num += std::norm(air[i] - want[i]), den += std::norm(want[i]);
        err = 10 * std::log10(num / den);
      }
      if (err < best_err) best_err = err, best_bits = bits;
    }
    if (error_db) *error_db = best_err;
    std::vector<uint8_t> out(nbytes - 4 - 24, 0);
    for (size_t i = 24; i < nbytes - 4; i++) {
      uint8_t byte = 0;
      for (size_t k = 0; k < 8; k++) byte |= uint8_t(((best_bits[16 + i * 8 + k] ^ seq[16 + i * 8 + k]) & 1) << k);
      out[i - 24] = byte;
    }
    return out;
  }

 protected:
  using cf = std::complex<float>;
  static constexpr size_t kRound = 512;  // symbols in the circle: a power of two above a frame's 474
  static constexpr double kFs = 20e6, kLambda = 0.02;  // kLambda: what a tone's own size costs, against the error
  static cf mul(cf a, cf b) { return {a.real() * b.real() - a.imag() * b.imag(), a.real() * b.imag() + a.imag() * b.real()}; }

  // A frequency k of the circle's kRound * 72 belongs to the small sum k % kRound; `_ks`: those in the band, sum by sum
  // (`_from`: where each begins).
  void prepare() const {
    const size_t len = kRound * kSym;
    _circle.resize(len);
    for (size_t i = 0; i < len; i++) _circle[i] = cf(float(std::cos(2 * kPi * double(i) / double(len))), float(-std::sin(2 * kPi * double(i) / double(len))));
    _from.assign(1, 0);
    for (size_t v = 0; v < kRound; v++) {
      for (size_t k = v; k < len; k += kRound)
        if (in_band(freq(k, len, kFs))) _ks.push_back(uint32_t(k));
      _from.push_back(_ks.size());
    }
    // what each tone gives at each of them: a symbol is 72 samples of it, 8 of them the prefix
    _tone.resize(_ks.size() * 56);
    std::vector<double> w(56, 0.0);
    for (size_t q = 0; q < _ks.size(); q++)
      for (size_t i = 0; i < 56; i++) {
        const double c = double(_bins[i]) / 64, step = 2 * kPi * (c - double(_ks[q]) / double(len));
        const cd z = std::polar(1.0, step), whole = std::abs(cd(1) - z) < 1e-9 ? cd(kSym) : (cd(1) - std::polar(1.0, step * kSym)) / (cd(1) - z);
        const cd g = whole * std::polar(0.125, -2 * kPi * c * kCp);
        _tone[q * 56 + i] = cf(g), w[i] += std::norm(g);
      }
    const double most = *std::max_element(w.begin(), w.end());
    _w = w;
    for (double &x : _w) x /= most;
    // each small sum's answer: S* (S S* + 72 lambda)^-1, S its rows of _tone without the pilots
    _answer.assign(_ks.size() * 56, cf(0, 0));
    for (size_t v = 0; v < kRound; v++) {
      const size_t at = _from[v], r = _from[v + 1] - at;
      std::vector<cd> m(r * r), inv(r * r, cd(0, 0));
      for (size_t a = 0; a < r; a++)
        for (size_t b = 0; b < r; b++) {
          cd sum = a == b ? cd(kSym * kLambda) : cd(0, 0);
          for (size_t i = 0; i < 56; i++)
            if (!_pilot[i]) sum += cd(_tone[(at + a) * 56 + i]) * std::conj(cd(_tone[(at + b) * 56 + i]));
          m[a * r + b] = sum;
        }
      for (size_t a = 0; a < r; a++) inv[a * r + a] = 1;
      for (size_t a = 0; a < r; a++) {  // (Gauss-Jordan: positive definite, so no pivoting)
        const cd d = cd(1) / m[a * r + a];
        for (size_t c = 0; c < r; c++) m[a * r + c] *= d, inv[a * r + c] *= d;
        for (size_t b = 0; b < r; b++) {
          if (b == a) continue;
          const cd f = m[b * r + a];
          for (size_t c = 0; c < r; c++) m[b * r + c] -= f * m[a * r + c], inv[b * r + c] -= f * inv[a * r + c];
        }
      }
      for (size_t b = 0; b < r; b++)
        for (size_t i = 0; i < 56; i++) {
          if (_pilot[i]) continue;
          cd sum(0, 0);
          for (size_t a = 0; a < r; a++) sum += std::conj(cd(_tone[(at + a) * 56 + i])) * inv[a * r + b];
          _answer[(at + b) * 56 + i] = cf(sum);
        }
    }
  }
  // A signal's spectrum at the band's frequencies (_ks): a transform over the symbols for each of their 72 samples,
  // then the sum over those.
  std::vector<cf> band_of(const std::vector<cd> &signal) const {
    const Fft over(kRound);
    std::vector<cf> rows(kRound * kSym);
    std::vector<cd> line(kRound);
    for (size_t n = 0; n < kSym; n++) {
      for (size_t s = 0; s < kRound; s++) line[s] = signal[s * kSym + n];
      over.forward(line);
      for (size_t v = 0; v < kRound; v++) rows[v * kSym + n] = cf(line[v]);
    }
    std::vector<cf> out(_ks.size());
    for (size_t v = 0; v < kRound; v++)
      for (size_t q = _from[v]; q < _from[v + 1]; q++) {
        cf sum(0, 0);
        for (size_t n = 0; n < kSym; n++) sum += mul(rows[v * kSym + n], _circle[size_t(_ks[q]) * n % _circle.size()]);
        out[q] = sum;
      }
    return out;
  }
  // The same for a frame of ns x 56 tones.
  std::vector<cf> spectrum(const std::vector<cd> &X, size_t ns) const {
    const Fft over(kRound);
    std::vector<cf> rows(kRound * 56);
    std::vector<cd> line(kRound);
    for (size_t i = 0; i < 56; i++) {
      std::fill(line.begin(), line.end(), cd(0, 0));
      for (size_t s = 0; s < ns; s++) line[s] = X[s * 56 + i];
      over.forward(line);
      for (size_t v = 0; v < kRound; v++) rows[v * 56 + i] = cf(line[v]);
    }
    std::vector<cf> out(_ks.size());
    for (size_t v = 0; v < kRound; v++)
      for (size_t q = _from[v]; q < _from[v + 1]; q++) {
        cf sum(0, 0);
        for (size_t i = 0; i < 56; i++) sum += mul(rows[v * 56 + i], _tone[q * 56 + i]);
        out[q] = sum;
      }
    return out;
  }
  // The data tones (ns x 56, the pilots' places 0) whose signal is nearest that spectrum.
  std::vector<cd> nearest(const std::vector<cf> &want, size_t ns) const {
    const Fft over(kRound);
    std::vector<cf> rows(kRound * 56, cf(0, 0));
    for (size_t v = 0; v < kRound; v++)
      for (size_t q = _from[v]; q < _from[v + 1]; q++)
        for (size_t i = 0; i < 56; i++) rows[v * 56 + i] += mul(_answer[q * 56 + i], want[q]);
    std::vector<cd> X(ns * 56), line(kRound);
    for (size_t i = 0; i < 56; i++) {
      if (_pilot[i]) continue;
      for (size_t v = 0; v < kRound; v++) line[v] = cd(rows[v * 56 + i]);
      over.inverse(line);
      for (size_t s = 0; s < ns; s++) X[s * 56 + i] = line[s];
    }
    return X;
  }
  std::vector<cd> pilots_of(size_t ns) const {
    // the pilots (802.11's polarity sequence)
    std::vector<cd> P(ns * 56, cd(0, 0));
    {
      std::vector<int> pol;
      int r[7] = {1, 1, 1, 1, 1, 1, 1};
      for (int i = 0; i < 127; i++) {
        const int b = r[6] ^ r[3];
        pol.push_back(1 - 2 * b);
        for (int k = 6; k > 0; k--) r[k] = r[k - 1];
        r[0] = b;
      }
      const int sg[4] = {1, 1, 1, -1};
      for (size_t s = 0; s < ns; s++)
        for (int i = 0, m = 0; i < 56; i++)
          if (_pilot[i]) P[s * 56 + size_t(i)] = double(sg[(m++ + int(s)) % 4] * pol[(s + 3) % 127]);
    }
    return P;
  }
  static constexpr int kPuncture[10] = {1, 1, 1, 0, 0, 1, 1, 0, 0, 1};
  static double level(int bits) {  // of 64-QAM
    static const double kLevels[8] = {-7, -5, -1, -3, 7, 5, 1, 3};
    return kLevels[bits] / std::sqrt(42.0);
  }
  std::vector<uint8_t> bits_near(const std::vector<cd> &X, double alpha, size_t wanted, size_t ns, const std::vector<int> &known) const {
    std::vector<float> mother(ns * kNdbps * 2, 0.0f);
    float levels[8];
    for (int i = 0; i < 8; i++) levels[i] = float(level(i));
    size_t o = 0;
    for (size_t s = 0; s < ns; s++) {
      float llr[kNcbps] = {};
      for (int i = 0, j = 0; i < 56 && s < wanted; i++) {
        if (_pilot[i]) continue;
        const cd y = X[s * 56 + size_t(i)] / alpha;
        const float weight = float(_w[size_t(i)] + 0.003);
        for (int axis = 0; axis < 2; axis++) {
          const float part = float(axis == 0 ? y.real() : y.imag());
          float d[8];
          for (int lv = 0; lv < 8; lv++) d[lv] = (part - levels[lv]) * (part - levels[lv]);
          float *const to = &llr[j * 6 + axis * 3];
          to[0] = (std::min({d[4], d[5], d[6], d[7]}) - std::min({d[0], d[1], d[2], d[3]})) * weight;
          to[1] = (std::min({d[2], d[3], d[6], d[7]}) - std::min({d[0], d[1], d[4], d[5]})) * weight;
          to[2] = (std::min({d[1], d[3], d[5], d[7]}) - std::min({d[0], d[2], d[4], d[6]})) * weight;
        }
        j++;
      }
      for (int k = 0; k < kNcbps; k++) {
        while (!kPuncture[o % 10]) o++;
        mother[o++] = llr[_perm[k]];
      }
    }
    return viterbi(mother, known);
  }
  std::vector<cd> tones_of(const std::vector<uint8_t> &bits, const std::vector<cd> &P, double alpha, size_t ns) const {
    const std::vector<uint8_t> coded = encode(bits);
    std::vector<cd> X(ns * 56);
    size_t o = 0;
    for (size_t s = 0; s < ns; s++) {
      uint8_t sent[kNcbps];
      for (int k = 0; k < kNcbps; k++) {
        while (!kPuncture[o % 10]) o++;
        sent[_perm[k]] = coded[o++];
      }
      const uint8_t *v = sent;
      for (size_t i = 0; i < 56; i++) {
        if (_pilot[i]) {
          X[s * 56 + i] = P[s * 56 + i] * alpha;
        } else {
          X[s * 56 + i] = cd(level(v[0] * 4 + v[1] * 2 + v[2]), level(v[3] * 4 + v[4] * 2 + v[5])) * alpha;
          v += 6;
        }
      }
    }
    return X;
  }

  static constexpr int kCp = 8, kSym = 72, kNcbps = 312, kNdbps = 260;
  static constexpr uint8_t kHeader[24] = {0x40, 0, 0, 0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x02, 0x46,
                                          0x50, 0x56, 0, 1, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0, 0};
  bool in_band(double f) const { return f >= _lo - _off && f <= _hi - _off; }
  static double freq(size_t k, size_t n, double fs) {  // numpy's fftfreq
    const long kk = k < (n + 1) / 2 ? long(k) : long(k) - long(n);
    return double(kk) * fs / double(n);
  }
  static std::vector<uint8_t> scrambler(size_t n) {
    std::vector<uint8_t> s = {1, 1, 1, 1, 0, 0, 0};
    while (s.size() < n) s.push_back(s[s.size() - 7] ^ s[s.size() - 4]);
    s.resize(n);
    return s;
  }
  std::vector<uint8_t> encode(const std::vector<uint8_t> &bits) const {
    std::vector<uint8_t> out(2 * bits.size());
    unsigned reg = 0;
    for (size_t t = 0; t < bits.size(); t++) {
      const unsigned full = (unsigned(bits[t]) << 6) | reg;
      out[2 * t] = uint8_t(_outbit[full][0]), out[2 * t + 1] = uint8_t(_outbit[full][1]);
      reg = full >> 1;
    }
    return out;
  }
  std::vector<uint8_t> viterbi(const std::vector<float> &llr, const std::vector<int> &known) const {
    // State s comes from 2s and 2s + 1 (mod 64), with bit s >> 5: s and s + 32 have the same two before them. In arrays
    // of 32, which compilers do several at a time.
    const size_t T = llr.size() / 2;
    float sign[4][32][2];  // [bit * 2 + which one before][s % 32][coded bit]
    for (int bit = 0; bit < 2; bit++)
      for (int c = 0; c < 2; c++)
        for (int s = 0; s < 32; s++)
          for (int o = 0; o < 2; o++) sign[bit * 2 + c][s][o] = 1.0f - 2.0f * float(_outbit[(bit << 6) | (2 * s + c)][o]);
    float s0[4][32], s1[4][32];
    for (int i = 0; i < 4; i++)
      for (int s = 0; s < 32; s++) s0[i][s] = sign[i][s][0], s1[i][s] = sign[i][s][1];
    float m[64], even[32], odd[32];
    std::fill(m, m + 64, -1e9f);
    m[0] = 0;
    std::vector<uint8_t> back(T * 64);
    for (size_t t = 0; t < T; t++) {
      const float a = llr[2 * t], b = llr[2 * t + 1];
      for (int s = 0; s < 32; s++) even[s] = m[2 * s], odd[s] = m[2 * s + 1];
      for (int bit = 0; bit < 2; bit++) {
        const float *const e0 = s0[bit * 2], *const e1 = s1[bit * 2], *const o0 = s0[bit * 2 + 1], *const o1 = s1[bit * 2 + 1];
        float *const to = m + 32 * bit;
        uint8_t *const from = &back[t * 64 + size_t(32 * bit)];
        for (int s = 0; s < 32; s++) {
          const float c0 = even[s] + e0[s] * a + e1[s] * b, c1 = odd[s] + o0[s] * a + o1[s] * b;
          from[s] = c1 > c0;
          to[s] = c1 > c0 ? c1 : c0;
        }
      }
      if (t < known.size() && known[t] >= 0) std::fill(m + 32 * (1 - known[t]), m + 32 * (1 - known[t]) + 32, -1e9f);
      if ((t & 63) == 63) {  // (kept small: a float has 24 bits)
        float top = m[0];
        for (int s = 1; s < 64; s++) top = m[s] > top ? m[s] : top;
        for (int s = 0; s < 64; s++) m[s] -= top;
      }
    }
    int s = int(std::max_element(m, m + 64) - m);
    std::vector<uint8_t> bits(T);
    for (size_t t = T; t-- > 0;) {
      bits[t] = uint8_t(s >> 5);
      s = ((s << 1) & 63) | back[t * 64 + size_t(s)];
    }
    return bits;
  }
  double _lo, _hi, _off;
  mutable std::once_flag _once;
  mutable std::vector<double> _w;  // how much of each tone the band lets through
  mutable std::vector<cf> _circle, _tone, _answer;
  mutable std::vector<uint32_t> _ks;
  mutable std::vector<size_t> _from;
 public:
  std::vector<double> _scales = {0.6, 0.75, 0.9};
 protected:
  int _used[56], _bins[56], _perm[kNcbps], _outbit[128][2];
  bool _pilot[56];
};

}  // namespace kp::reply
