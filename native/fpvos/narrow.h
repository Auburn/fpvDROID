// SPDX-License-Identifier: GPL-2.0-or-later
//
// A reply's frame made narrowband (the adapter's clock halved or quartered: the same 64 tones then sit closer, and more
// of the frame's power falls in the reply's narrow band), from its 20 MHz frame's body. For a weak link.
#pragma once
#include "reply_make.h"

namespace kp::reply {

class NarrowMaker : private FrameMaker {
 public:
  // lo, hi, off: as for the 20 MHz frame (FrameMaker). fs: 10e6 or 5e6. step: how far the adapter's carrier is moved
  // from the wide frames' (its channels are 5 MHz apart).
  NarrowMaker(double lo, double hi, double off, double fs, double step)
      : FrameMaker(lo - (off + step), hi - (off + step), 0), _wide(lo, hi, off), _fs(fs), _pre(off + step) {}

  // The narrow body (7704 bytes at 10 MHz, 3869 at 5) of a 20 MHz body of `n` bytes.
  std::vector<uint8_t> make(const uint8_t *body, size_t n) const {
    static const std::array<double, 3> kScales = {0.6, 0.75, 0.9};
    const std::vector<cd> burst = _wide.air(body, n);
    const double FS = _fs;
    constexpr int kCp = 8, kSym = 72;
    size_t n0 = burst.size();
    std::vector<cd> src = burst;
    {
      for (size_t n = 0; n < n0; n++) {
        const double a = -2 * kPi * _pre * double(n) / 20e6;
        src[n] *= cd(std::cos(a), std::sin(a));
      }
    }
    {  // the burst at 20 MS/s, brought down to the frame's rate (its band is cut to what the rate holds)
      const size_t d = size_t(20e6 / FS + 0.5), m = n0 / d;
      Fft fb(n0);
      fb.forward(src);
      std::vector<cd> low(m, cd(0, 0));
      for (size_t k = 0; k < m; k++) {
        const long kk = k < (m + 1) / 2 ? long(k) : long(k) - long(m);
        low[k] = src[kk >= 0 ? size_t(kk) : size_t(long(n0) + kk)] / double(d);
      }
      Fft fm(m);
      fm.inverse(low);
      src = low;
      n0 = m;
    }
    const std::vector<cd> &burst_ = src;
    std::vector<cd> X0(n0);
    for (size_t n = 0; n < n0; n++) {
      const double a = -2 * kPi * _off * double(n) / FS;
      X0[n] = burst_[n] * cd(std::cos(a), std::sin(a));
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
      for (int it = 0; it < (round == 0 ? 40 : 14); it++) {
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
      std::vector<uint8_t> bits = viterbi(std::vector<float>(mother.begin(), mother.end()), known);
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
      const size_t ns_ = kScales.size();
      std::vector<double> errs(ns_, 0.0);
      for (size_t i = 0; i < ns_; i++)
        jobs.push_back(std::async(std::launch::async, [&, i] { return one_scale(kScales[i], &errs[i]); }));
      for (size_t i = 0; i < ns_; i++) {
        std::vector<uint8_t> bits = jobs[i].get();
        if (errs[i] < best_err) best_err = errs[i], best_bits = bits;
      }
    }
    std::vector<uint8_t> out(nbytes - 4 - 24, 0);
    for (size_t i = 0; i < nbytes; i++) {
      uint8_t byte = 0;
      for (int k = 0; k < 8; k++) byte |= uint8_t(((best_bits[16 + i * 8 + size_t(k)] ^ seq[16 + i * 8 + size_t(k)]) & 1) << k);
      if (i >= 24 && i < nbytes - 4) out[i - 24] = byte;
    }
    return out;
  }

 private:
  FrameMaker _wide;
  double _fs, _pre;
};

}  // namespace kp::reply
