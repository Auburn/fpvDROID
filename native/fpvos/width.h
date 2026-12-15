// The air unit's width, 5 or 10 MHz, read from where its signal lies. For the 10 MHz link only: 20 MS/s with the
// adapter on 5845 MHz and the air unit on 5839, so its bursts lie 3.7 to 8.3 MHz below at 5 MHz and 1 to 10 MHz below
// at 10. (Counting the 140 us shifts of its bursts instead was a guess that, once wrong, stayed wrong.)
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace app {
namespace solo {

class WidthMeter {
public:
  WidthMeter() {
    for (int f = 0; f < kProbes; f++)
      for (int n = 0; n < kLen; n++) {
        const double a = -2 * 3.14159265358979323846 * kBins[f] * n / kLen;
        _re[f][n] = float(std::cos(a)), _im[f][n] = float(std::sin(a));
      }
  }
  void reset() { _peak = 0, _wide = _narrow = _banks = _is = 0; }

  // One bank: 8192 samples, I and Q. 10: its signal has lately been 10 MHz wide; 5: 5 MHz; 0: not known yet.
  int add(const int16_t *iq) {
    if (_seen++ % kEvery) return _is;
    // (a few short stretches of one bank in eight: the thread this runs on has the whole stream to keep up with)
    for (int at = 0; at + kLen <= 8192; at += 8 * kLen) {
      float p[kProbes];
      for (int f = 0; f < kProbes; f++) {
        float re = 0, im = 0;
        for (int n = 0; n < kLen; n++) {
          const float i = iq[2 * (at + n)], q = iq[2 * (at + n) + 1];
          re += i * _re[f][n] - q * _im[f][n], im += i * _im[f][n] + q * _re[f][n];
        }
        p[f] = re * re + im * im;
      }
      // (in both widths; the middle of both; in the 10 MHz one only; 3 and 4 MHz above, where neither is)
      const float inner = (p[0] + p[1] + p[2] + p[3]) / 4, middle = (p[4] + p[5]) / 2, outer = (p[6] + p[7] + p[8] + p[9]) / 4;
      const float beside = (p[10] + p[11]) / 2;
      // Only the air unit's bursts count: our own replies are only 2.4 MHz wide, and noise is as strong beside the
      // signal as in it. Of those, the ones near the strongest lately. (The strongest of them alone sets that: replies
      // heard louder than the air unit would otherwise hide it.)
      if (middle <= 0 || inner < middle / 4 || beside > middle / 10) continue;
      _peak = std::max(_peak * 0.995f, middle);
      if (middle < _peak / 20) continue;
      if (outer > 0.4f * inner) _wide++;
      else if (outer < 0.1f * inner) _narrow++;
    }
    if (++_banks >= kBanks) {
      if (_wide >= kVotes && _wide > 3 * _narrow) _is = 10;
      else if (_narrow >= kVotes && _narrow > 3 * _wide) _is = 5;
      _wide = _narrow = _banks = 0;
    }
    return _is;
  }

private:
  static constexpr int kLen = 256, kProbes = 12, kEvery = 8, kBanks = 32, kVotes = 24;  // (a verdict: 0.1 s)
  static constexpr int kBins[kProbes] = {-102, -99, -51, -49, -77, -74, -32, -29, -26, -22, 38, 51};  // of 78.125 kHz
  std::array<std::array<float, kLen>, kProbes> _re{}, _im{};
  float _peak = 0;
  int _wide = 0, _narrow = 0, _banks = 0, _is = 0;
  unsigned _seen = 0;
};

}  // namespace solo
}  // namespace app
