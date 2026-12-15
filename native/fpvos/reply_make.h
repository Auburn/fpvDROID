// A command reply the app makes itself, from the command alone: no recording of that command.
//
// Four steps, each checked against the Python tools that found them (native/tests/reply_msg.py, reply_say.py,
// native/tools/ar_txtest_frame.py), whose answers are saved by native/tests/reply_export.py:
//   1. the 800 message bits: air_message(sequence, command, payload), then zeros (what the goggles send);
//   2. the 3024 bits of the reply: a base reply with its message changed, and the checksum-type bits that follow the
//      message (a linear code over GF(2), learned: tables from the export);
//   3. the radio signal: a recorded carrier burst of the goggles' reply with the tones of the changed bits turned over;
//   4. the 802.11n frame body whose air signal imitates that burst (least squares for the tones, then a Viterbi pass).
// Portable C++ (no x86-only code). Slow steps (3, 4) take seconds: call from a thread of their own.
#pragma once
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <future>
#include <map>
#include <string>
#include <vector>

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

// ---------------------------------------------------------------- the tables ----
struct Tables {
  std::vector<int16_t> col, free_cols, names, have, seqc, tones;
  std::vector<uint8_t> inv, G, SOL, carrier_bits;  // G: names x free (0/1), SOL: 14 x 808
  std::vector<std::complex<float>> carrier, symbols;  // the carrier burst at 20 MS/s; its 14 data symbols x 216 tones
  std::map<std::string, double> meta;
  std::string error;

  static std::vector<uint8_t> read_file(const std::string &path) {
    std::vector<uint8_t> v;
    if (FILE *f = std::fopen(path.c_str(), "rb")) {
      std::fseek(f, 0, SEEK_END);
      v.resize(size_t(std::ftell(f)));
      std::fseek(f, 0, SEEK_SET);
      v.resize(std::fread(v.data(), 1, v.size(), f));
      std::fclose(f);
    }
    return v;
  }
  template <class T>
  bool load_vec(const std::string &dir, const char *name, std::vector<T> &out) {
    const std::vector<uint8_t> b = read_file(dir + name);
    if (b.empty()) return error = std::string(name) + " is missing", false;
    out.resize(b.size() / sizeof(T));
    std::memcpy(out.data(), b.data(), out.size() * sizeof(T));
    return true;
  }
  bool load(const std::string &dir) {  // dir ends with a separator
    if (!(load_vec(dir, "col.i16", col) && load_vec(dir, "inv.u8", inv) && load_vec(dir, "free.i16", free_cols) &&
          load_vec(dir, "names.i16", names) && load_vec(dir, "G.u8", G) && load_vec(dir, "have.i16", have) &&
          load_vec(dir, "SOL.u8", SOL) && load_vec(dir, "seqc.i16", seqc) && load_vec(dir, "tones.i16", tones) &&
          load_vec(dir, "carrier_bits.u8", carrier_bits) && load_vec(dir, "carrier.cf32", carrier) &&
          load_vec(dir, "symbols.cf32", symbols)))
      return false;
    const std::vector<uint8_t> m = read_file(dir + "meta.txt");
    std::string text(m.begin(), m.end()), key;
    size_t at = 0;
    while (at < text.size()) {
      size_t e = text.find('\n', at);
      if (e == std::string::npos) e = text.size();
      const std::string line = text.substr(at, e - at);
      const size_t sp = line.find(' ');
      if (sp != std::string::npos) meta[line.substr(0, sp)] = std::atof(line.c_str() + sp + 1);
      at = e + 1;
    }
    return meta.count("start") && meta.count("lo") ? true : (error = "meta.txt is wrong", false);
  }
};

// ---------------------------------------------------------------- 2: the reply's bits ----
inline int seq_of(const Tables &T, const std::vector<uint8_t> &r) {
  int s = 0;
  for (int i = 0; i < 8; i++) s |= int(r[size_t(T.seqc[size_t(i)])]) << i;
  return s;
}

// `base`: the 3024 bits of a command reply (its sequence number stays). `message`: the 800 new message bits.
inline std::vector<uint8_t> change(const Tables &T, const std::vector<uint8_t> &base, const std::vector<uint8_t> &message) {
  const size_t F = T.free_cols.size(), N = T.names.size();
  std::vector<int> index(3024, -1);
  for (size_t k = 0; k < F; k++) index[size_t(T.free_cols[k])] = int(k);
  std::vector<uint8_t> dm(808, 0), df(F, 0);
  for (size_t j = 0; j < 800; j++) dm[j] = (base[size_t(T.col[j])] ^ T.inv[j]) ^ message[j];  // (the 8 sequence bits: 0)
  std::vector<uint8_t> dbody(14, 0);
  for (size_t r = 0; r < 14; r++) {
    int s = 0;
    for (size_t j = 0; j < 808; j++) s ^= T.SOL[r * 808 + j] & dm[j];
    dbody[r] = uint8_t(s & 1);
  }
  for (size_t j = 0; j < 800; j++)
    if (dm[j]) df[size_t(index[size_t(T.col[j])])] ^= 1;
  for (size_t k = 0; k < T.have.size(); k++)
    if (dbody[k]) df[size_t(index[size_t(T.have[k])])] ^= 1;
  std::vector<uint8_t> out = base;
  for (size_t k = 0; k < F; k++) out[size_t(T.free_cols[k])] ^= df[k];
  for (size_t n = 0; n < N; n++) {
    int s = 0;
    const uint8_t *g = &T.G[n * F];
    for (size_t k = 0; k < F; k++) s ^= g[k] & df[k];
    out[size_t(T.names[n])] ^= uint8_t(s & 1);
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

// The carrier burst (size samples at 20 MS/s) with the tones of the bits that differ from the carrier's turned over.
inline std::vector<cd> burst_of(const Tables &T, const std::vector<uint8_t> &new_bits) {
  const int L = int(T.meta.at("L")), NFFT = int(T.meta.at("NFFT")), start = int(T.meta.at("start"));
  const size_t leny = size_t(T.meta.at("leny")), total = size_t(T.meta.at("nsamples"));
  const double cfo = T.meta.at("cfo"), FS = T.meta.at("FS"), fc = T.meta.at("fc");
  const long p = long(T.meta.at("p")), onset = long(T.meta.at("onset"));
  const int lead = int(T.meta.at("lead")), size = int(T.meta.at("size"));
  std::vector<cd> delta(leny, cd(0, 0));
  for (int i = 0; i < 14; i++) {
    std::vector<int> k;
    for (int j = 0; j < 216; j++)
      if (T.carrier_bits[size_t(i * 216 + j)] != new_bits[size_t(i * 216 + j)]) k.push_back(j);
    if (k.empty()) continue;
    for (int n = 0; n < L; n++) {
      cd acc(0, 0);
      for (int j : k) {
        const double a = 2 * kPi * double(n - 26) * double(T.tones[size_t(j)]) / double(NFFT);
        const std::complex<float> sv = T.symbols[size_t(i * 216 + j)];
        acc += cd(std::cos(a), std::sin(a)) * (cd(sv.real(), sv.imag()) * -2.0);
      }
      const size_t at = size_t(start + (i + 2) * L) + size_t(n);
      if (at < leny) delta[at] += acc / double(NFFT);
    }
  }
  for (size_t n = 0; n < leny; n++) {
    const double a = 2 * kPi * cfo * double(n) / FS;
    delta[n] *= cd(std::cos(a), std::sin(a));
  }
  std::vector<cd> up = resample_poly(delta, 25, 7);
  up.resize(total, cd(0, 0));
  cd mean(0, 0);
  for (const auto &v : T.carrier) mean += cd(v.real(), v.imag());
  mean /= double(T.carrier.size());
  std::vector<cd> out(static_cast<size_t>(size), cd(0, 0));
  for (int n = 0; n < size; n++) {
    const size_t idx = size_t(onset - lead - p) + size_t(n);
    const double a = 2 * kPi * fc * double(p + long(idx)) / 20e6;
    const cd s(T.carrier[idx].real(), T.carrier[idx].imag());
    out[size_t(n)] = s + up[idx] * cd(std::cos(a), std::sin(a)) - mean;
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

  // The body (15374 bytes for a 34000-sample burst); `error_db`: how far the frame's air signal is from the burst.
  std::vector<uint8_t> make(const std::vector<cd> &burst, double *error_db = nullptr) const {
    const double FS = 20e6;
    const size_t n0 = burst.size();
    std::vector<cd> X0(n0);
    for (size_t n = 0; n < n0; n++) {
      const double a = -2 * kPi * _off * double(n) / FS;
      X0[n] = burst[n] * cd(std::cos(a), std::sin(a));
    }
    Fft f0(n0);
    f0.forward(X0);
    for (size_t k = 0; k < n0; k++)
      if (!in_band(freq(k, n0, FS))) X0[k] = 0;
    f0.inverse(X0);
    const size_t wanted = n0 / kSym, ns = wanted + 2, len = ns * kSym;
    std::vector<cd> t(len, cd(0, 0));
    double pw = 0;
    for (size_t i = 0; i < wanted * kSym; i++) t[i] = X0[i], pw += std::norm(X0[i]);
    pw = std::sqrt(pw / double(wanted * kSym));
    for (cd &v : t) v /= pw;
    Fft ff(len);
    std::vector<uint8_t> H(len);
    for (size_t k = 0; k < len; k++) H[k] = in_band(freq(k, len, FS));
    const auto filt = [&](std::vector<cd> s) {
      ff.forward(s);
      for (size_t k = 0; k < len; k++)
        if (!H[k]) s[k] = 0;
      ff.inverse(s);
      return s;
    };
    Fft f64(64);
    const auto ofdm = [&](const std::vector<cd> &X) {  // ns x 56 -> ns*72 samples
      std::vector<cd> y(ns * kSym);
      std::vector<cd> g(64);
      for (size_t s = 0; s < ns; s++) {
        std::fill(g.begin(), g.end(), cd(0, 0));
        for (int i = 0; i < 56; i++) g[size_t(_bins[i])] = X[s * 56 + size_t(i)];
        f64.inverse(g);
        for (int i = 0; i < 64; i++) g[size_t(i)] *= 8;
        for (int i = 0; i < kCp; i++) y[s * kSym + size_t(i)] = g[size_t(64 - kCp + i)];
        for (int i = 0; i < 64; i++) y[s * kSym + size_t(kCp + i)] = g[size_t(i)];
      }
      return y;
    };
    const auto AH = [&](const std::vector<cd> &sig) {  // ns*72 -> ns x 56
      std::vector<cd> out(ns * 56);
      std::vector<cd> z(64);
      for (size_t s = 0; s < ns; s++) {
        for (int i = 0; i < 64; i++) z[size_t(i)] = sig[s * kSym + size_t(kCp + i)];
        for (int i = 0; i < kCp; i++) z[size_t(64 - kCp + i)] += sig[s * kSym + size_t(i)];
        f64.forward(z);
        for (int i = 0; i < 56; i++) out[s * 56 + size_t(i)] = z[size_t(_bins[i])] / 8.0;
      }
      return out;
    };
    // the pilots (802.11's polarity sequence)
    std::vector<int> pol;
    {
      int r[7] = {1, 1, 1, 1, 1, 1, 1};
      for (int i = 0; i < 127; i++) {
        const int b = r[6] ^ r[3];
        pol.push_back(1 - 2 * b);
        for (int k = 6; k > 0; k--) r[k] = r[k - 1];
        r[0] = b;
      }
    }
    std::vector<cd> P(ns * 56, cd(0, 0));
    for (size_t s = 0; s < ns; s++)
      for (int m = 0; m < 4; m++) {
        const int k_ = m == 0 ? -21 : m == 1 ? -7 : m == 2 ? 7 : 21;
        int idx = 0;
        for (int i = 0; i < 56; i++)
          if (_used[i] == k_) idx = i;
        const int sg[4] = {1, 1, 1, -1};
        P[s * 56 + size_t(idx)] = double(sg[(m + int(s)) % 4] * pol[(s + 3) % 127]);
      }
    const double lam = 0.02;
    const auto Mop = [&](const std::vector<cd> &X) {
      std::vector<cd> in(X.size());
      for (size_t s = 0; s < ns; s++)
        for (int i = 0; i < 56; i++) in[s * 56 + size_t(i)] = _pilot[i] ? cd(0, 0) : X[s * 56 + size_t(i)];
      std::vector<cd> o = AH(filt(ofdm(in)));
      for (size_t s = 0; s < ns; s++)
        for (int i = 0; i < 56; i++) o[s * 56 + size_t(i)] = _pilot[i] ? cd(0, 0) : o[s * 56 + size_t(i)] + lam * X[s * 56 + size_t(i)];
      return o;
    };
    // the weight of each tone through the band filter
    std::vector<double> w(56, 0);
    {
      // (a tone's power through the band filter: the same in every symbol, so a stretch of 64 symbols tells it)
      const size_t wn = 64, wlen = wn * kSym;
      Fft fw(wlen);
      std::vector<uint8_t> Hw(wlen);
      for (size_t k = 0; k < wlen; k++) Hw[k] = in_band(freq(k, wlen, FS));
      std::vector<std::future<void>> jobs;
      for (int c = 0; c < 56; c++)
        jobs.push_back(std::async(std::launch::async, [&, c] {
          uint32_t rnd = 12345u + uint32_t(c) * 7919u;
          std::vector<cd> y(wlen, cd(0, 0)), g(64);
          Fft f64w(64);
          for (size_t s = 0; s < wn; s++) {
            rnd = rnd * 1664525u + 1013904223u;
            const double a = 2 * kPi * double(rnd >> 8) / 16777216.0;
            std::fill(g.begin(), g.end(), cd(0, 0));
            g[size_t(_bins[c])] = cd(std::cos(a), std::sin(a));
            f64w.inverse(g);
            for (int i = 0; i < 64; i++) g[size_t(i)] *= 8;
            for (int i = 0; i < kCp; i++) y[s * kSym + size_t(i)] = g[size_t(64 - kCp + i)];
            for (int i = 0; i < 64; i++) y[s * kSym + size_t(kCp + i)] = g[size_t(i)];
          }
          fw.forward(y);
          for (size_t k = 0; k < wlen; k++)
            if (!Hw[k]) y[k] = 0;
          fw.inverse(y);
          double m = 0;
          for (const cd &v : y) m += std::norm(v);
          w[size_t(c)] = m / double(y.size());
        }));
      for (auto &j : jobs) j.get();
      const double mx = *std::max_element(w.begin(), w.end());
      for (double &v : w) v /= mx;
    }
    // least squares for the data tones, then once more with the pilots' size the frame's own
    double amp = 1.0;
    std::vector<cd> Xc(ns * 56), Xls(ns * 56, cd(0, 0));
    for (int round = 0; round < 3; round++) {
      std::vector<cd> Pa(ns * 56);
      for (size_t i = 0; i < Pa.size(); i++) Pa[i] = P[i] * amp;
      std::vector<cd> diff = ofdm(Pa);
      for (size_t i = 0; i < diff.size(); i++) diff[i] = t[i] - diff[i];
      std::vector<cd> b = AH(filt(diff));
      for (size_t s = 0; s < ns; s++)
        for (int i = 0; i < 56; i++)
          if (_pilot[i]) b[s * 56 + size_t(i)] = 0;
      std::vector<cd> X = Xls, r = b, d;  // (rounds after the first start from the last answer: the pilots' size moved a little)
      const auto vdot = [](const std::vector<cd> &a, const std::vector<cd> &c) {
        cd s(0, 0);
        for (size_t i = 0; i < a.size(); i++) s += std::conj(a[i]) * c[i];
        return s;
      };
      if (round > 0) {
        const std::vector<cd> q0 = Mop(X);
        for (size_t i = 0; i < r.size(); i++) r[i] -= q0[i];
      }
      d = r;
      double rr = vdot(r, r).real();
      for (int it = 0; it < (round == 0 ? _iter0 : _iter1); it++) {
        const std::vector<cd> q = Mop(d);
        const double al = rr / vdot(d, q).real();
        for (size_t i = 0; i < X.size(); i++) X[i] += al * d[i], r[i] -= al * q[i];
        const double r2 = vdot(r, r).real();
        for (size_t i = 0; i < d.size(); i++) d[i] = r[i] + (r2 / rr) * d[i];
        rr = r2;
      }
      Xls = X;
      for (size_t i = 0; i < Xc.size(); i++) Xc[i] = X[i] + Pa[i];
      double sum = 0;
      size_t cnt = 0;
      for (size_t s = 0; s < ns; s++)
        for (int i = 0; i < 56; i++)
          if (w[size_t(i)] > 0.5 && !_pilot[i]) sum += std::norm(Xc[s * 56 + size_t(i)]), cnt++;
      amp = std::sqrt(sum / double(cnt)) / 0.75;
    }
    // the bits: soft values, Viterbi, and back to tones
    const size_t nbytes = (ns * kNdbps - 22) / 8;
    std::vector<uint8_t> seq = scrambler(ns * kNdbps);
    std::vector<int> known;
    {
      std::vector<uint8_t> fixed(16, 0);
      for (uint8_t byte : kHeader)
        for (int k = 0; k < 8; k++) fixed.push_back((byte >> k) & 1);
      for (size_t i = 0; i < fixed.size(); i++) known.push_back(fixed[i] ^ seq[i]);
    }
    std::vector<uint8_t> mask(ns * kNdbps * 2);
    {
      const int pun[10] = {1, 1, 1, 0, 0, 1, 1, 0, 0, 1};
      for (size_t i = 0; i < mask.size(); i++) mask[i] = uint8_t(pun[i % 10]);
    }
    std::vector<double> levels = {-7, -5, -1, -3, 7, 5, 1, 3};
    for (double &v : levels) v /= std::sqrt(42.0);
    double best_err = 1e300;
    std::vector<uint8_t> best_bits;
    const auto one_scale = [&](double scale, double *err_out) -> std::vector<uint8_t> {
      const double alpha = amp * 0.75 / scale;
      std::vector<double> llr(ns * kNcbps, 0.0);
      for (size_t s = 0; s < wanted; s++) {
        int j = 0;
        for (int i = 0; i < 56; i++) {
          if (_pilot[i]) continue;
          const cd y = Xc[s * 56 + size_t(i)] / alpha;
          const double wd = w[size_t(i)] + 0.003;
          for (int axis = 0; axis < 2; axis++) {
            const double part = axis == 0 ? y.real() : y.imag();
            for (int bit = 0; bit < 3; bit++) {
              double m1 = 1e300, m0 = 1e300;
              for (int lv = 0; lv < 8; lv++) {
                const double d2 = (part - levels[size_t(lv)]) * (part - levels[size_t(lv)]);
                if (((lv >> (2 - bit)) & 1) == 1) m1 = std::min(m1, d2); else m0 = std::min(m0, d2);
              }
              llr[s * kNcbps + size_t(j * 6 + axis * 3 + bit)] = (m1 - m0) * wd;
            }
          }
          j++;
        }
      }
      std::vector<double> mother(ns * kNdbps * 2, 0.0);
      {
        size_t o = 0;
        for (size_t s = 0; s < ns; s++)
          for (int k = 0; k < kNcbps; k++) {
            while (!mask[o]) o++;
            mother[o++] = llr[s * kNcbps + size_t(_perm[k])];
          }
      }
      std::vector<uint8_t> bits = viterbi(mother, known);
      std::vector<uint8_t> coded = encode(bits);
      std::vector<cd> Xq(ns * 56, cd(0, 0));
      {
        size_t o = 0;
        std::vector<uint8_t> sent(ns * kNcbps), cm;
        for (size_t i = 0; i < coded.size(); i++)
          if (mask[i]) cm.push_back(coded[i]);
        for (size_t s = 0; s < ns; s++)
          for (int k = 0; k < kNcbps; k++) sent[s * kNcbps + size_t(_perm[k])] = cm[o++];
        for (size_t s = 0; s < ns; s++) {
          int j = 0;
          for (int i = 0; i < 56; i++) {
            if (_pilot[i]) {
              Xq[s * 56 + size_t(i)] = P[s * 56 + size_t(i)] * alpha;
              continue;
            }
            const uint8_t *v = &sent[s * kNcbps + size_t(j * 6)];
            Xq[s * 56 + size_t(i)] = cd(levels[size_t(v[0] * 4 + v[1] * 2 + v[2])], levels[size_t(v[3] * 4 + v[4] * 2 + v[5])]) * alpha;
            j++;
          }
        }
      }
      const std::vector<cd> air = filt(ofdm(Xq));
      double num = 0, den = 0;
      for (size_t i = 0; i < wanted * kSym; i++) num += std::norm(air[i] - t[i]), den += std::norm(t[i]);
      *err_out = 10 * std::log10(num / den);
      return bits;
    };
    {
      std::vector<std::future<std::vector<uint8_t>>> jobs;
      const size_t ns_ = _scales.size();
      std::vector<double> errs(ns_, 0.0);
      for (size_t i = 0; i < ns_; i++)
        jobs.push_back(std::async(std::launch::async, [&, i] { return one_scale(_scales[i], &errs[i]); }));
      for (size_t i = 0; i < ns_; i++) {
        std::vector<uint8_t> bits = jobs[i].get();
        if (errs[i] < best_err) best_err = errs[i], best_bits = bits;
      }
    }
    if (error_db) *error_db = best_err;
    std::vector<uint8_t> out(nbytes - 4 - 24, 0);
    for (size_t i = 0; i < nbytes; i++) {
      uint8_t byte = 0;
      for (int k = 0; k < 8; k++) byte |= uint8_t(((best_bits[16 + i * 8 + size_t(k)] ^ seq[16 + i * 8 + size_t(k)]) & 1) << k);
      if (i >= 24 && i < nbytes - 4) out[i - 24] = byte;
    }
    return out;
  }

 private:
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
  std::vector<uint8_t> viterbi(const std::vector<double> &llr, const std::vector<int> &known) const {
    const size_t T = llr.size() / 2;
    int prev[64][2];
    double sign[64][2][2];
    for (int s = 0; s < 64; s++) {
      const int a = s >> 5;
      prev[s][0] = (s << 1) & 63, prev[s][1] = ((s << 1) & 63) | 1;
      for (int c = 0; c < 2; c++)
        for (int o = 0; o < 2; o++) sign[s][c][o] = 1.0 - 2.0 * _outbit[(a << 6) | prev[s][c]][o];
    }
    std::vector<double> m(64, -1e18), nm(64);
    m[0] = 0;
    std::vector<uint8_t> back(T * 64);
    for (size_t t = 0; t < T; t++) {
      for (int s = 0; s < 64; s++) {
        const double c0 = m[size_t(prev[s][0])] + sign[s][0][0] * llr[2 * t] + sign[s][0][1] * llr[2 * t + 1];
        const double c1 = m[size_t(prev[s][1])] + sign[s][1][0] * llr[2 * t] + sign[s][1][1] * llr[2 * t + 1];
        back[t * 64 + size_t(s)] = c1 > c0;
        nm[size_t(s)] = std::max(c0, c1);
      }
      m = nm;
      if (t < known.size() && known[t] >= 0)
        for (int s = 0; s < 64; s++)
          if ((s >> 5) != known[t]) m[size_t(s)] = -1e18;
    }
    int s = int(std::max_element(m.begin(), m.end()) - m.begin());
    std::vector<uint8_t> bits(T);
    for (size_t t = T; t-- > 0;) {
      bits[t] = uint8_t(s >> 5);
      s = prev[s][back[t * 64 + size_t(s)]];
    }
    return bits;
  }
  double _lo, _hi, _off;
 public:
  int _iter0 = 40, _iter1 = 14;
  std::vector<double> _scales = {0.6, 0.75, 0.9};
 private:
  int _used[56], _bins[56], _perm[kNcbps], _outbit[128][2];
  bool _pilot[56];
};

}  // namespace kp::reply
