// fpvDROID: a VTX's sound. See audio.h.
#include "audio.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "discriminator.h"

namespace kp {

// A Kaiser-windowed sinc, about 60 dB down in its stopband, of gain 1 at 0.
AudioDemod::Fir::Fir(int taps, double cutoff, double rate, int decimate) : h(taps), m(decimate) {
  const auto bessel = [](double x) {
    double sum = 1, term = 1;
    for (int k = 1; k < 30; k++) sum += term *= (x / (2 * k)) * (x / (2 * k));
    return sum;
  };
  double total = 0;
  for (int i = 0; i < taps; i++) {
    const double t = i - (taps - 1) / 2.0, u = 2.0 * i / (taps - 1) - 1;
    const double s = t == 0 ? 2 * cutoff / rate : std::sin(2 * M_PI * cutoff / rate * t) / (M_PI * t);
    const double v = s * bessel(5.65 * std::sqrt(std::max(0.0, 1 - u * u))) / bessel(5.65);
    h[i] = static_cast<float>(v);
    total += v;
  }
  for (float &v : h) v = static_cast<float>(v / total);
  buf.assign(taps + kChunk, 0.f);
  reset();
}

void AudioDemod::Fir::reset() {
  std::fill(buf.begin(), buf.end(), 0.f);
  fill = static_cast<int>(h.size()) - 1;
  skip = 0;
}

int AudioDemod::Fir::run(const float *x, int n, float *out) {
  const int taps = static_cast<int>(h.size());
  std::memcpy(buf.data() + fill, x, n * sizeof(float));
  fill += n;
  int at = skip, made = 0;
  for (; at + taps <= fill; at += m) {
    const float *b = buf.data() + at, *c = h.data();
    float sum = 0;
    for (int k = 0; k < taps; k++) sum += b[k] * c[k];
    out[made++] = sum;
  }
  const int used = std::min(at, fill);
  skip = at - used;
  fill -= used;
  std::memmove(buf.data(), buf.data() + used, fill * sizeof(float));
  return made;
}

AudioDemod::AudioDemod(double fs, const AudioOpts &o)
    : _fs(fs), _o(o),
      // to 1 MS/s: +-100 kHz passed, what would fold onto it (from 900 kHz) stopped
      _i1(static_cast<int>(std::lround(fs / 800e3 * 3.7)) | 1, 500e3, fs, static_cast<int>(std::lround(fs / 1e6))),
      _q1(_i1),
      // to 250 kS/s: 100 kHz passed, 150 kHz stopped
      _i2(75, 125e3, 1e6, 4), _q2(_i2),
      // the sound: 15 kHz passed, 33 kHz (which would fold onto it at 48 kHz) stopped
      _audio(51, 24e3, kMidRate, 1),
      _delay(kDelay, 0.f), _delay_bad(kDelay, 0), _step(kMidRate / kOutRate) {
  tune(o.subcarrier_hz);
  reset();
}

void AudioDemod::tune(double hz) {
  _fsc = hz;
  const long long a = std::llround(_fs), b = std::llround(hz);
  long long x = a, y = b;
  while (y) {
    const long long t = x % y;
    x = y;
    y = t;
  }
  const size_t len = static_cast<size_t>(a / x);
  _cos.resize(len);
  _sin.resize(len);
  for (size_t i = 0; i < len; i++) {
    const double p = -2 * M_PI * hz / _fs * static_cast<double>(i);
    _cos[i] = static_cast<float>(std::cos(p));
    _sin[i] = static_cast<float>(std::sin(p));
  }
  _nco = 0;
}

void AudioDemod::reset() {
  for (Fir *f : {&_i1, &_q1, &_i2, &_q2, &_audio}) f->reset();
  std::fill(_delay.begin(), _delay.end(), 0.f);
  std::fill(_delay_bad.begin(), _delay_bad.end(), 0);
  std::fill_n(_prev_r, 4, 1.f), std::fill_n(_prev_q, 4, 0.f), _zi = _zq = 0;
  _m1 = _m2 = 0;
  _held = _dc = _deem = _gain = _last = 0;
  _transient_gain = 1.f;
  _open = false;
  _good = _quiet = _bad = 0;
  _settle = 500;
  _pos = 0;
  _at = 0;
}

void AudioDemod::gap(std::vector<float> &pcm, uint64_t lost_samples) {
  constexpr size_t kFade = 480;  // 10 ms at 48 kHz
  const size_t missing = lost_samples
      ? std::min<size_t>(kOutRate, static_cast<size_t>(std::llround(static_cast<long double>(lost_samples) * kOutRate / _fs)))
      : 0;
  const size_t fade = missing ? std::min(kFade, missing) : kFade;
  const float from = _last;
  for (size_t i = 0; i < fade; ++i)
    pcm.push_back(from * (1.f - static_cast<float>(i + 1) / fade));
  if (missing > fade) pcm.insert(pcm.end(), missing - fade, 0.f);
  // Re-priming suppresses 500 mid-rate samples (2 ms); account for that interval in the audio timeline too.
  if (lost_samples) pcm.insert(pcm.end(), static_cast<size_t>(std::llround(500.0 * kOutRate / kMidRate)), 0.f);

  for (Fir *f : {&_i1, &_q1, &_i2, &_q2, &_audio}) f->reset();
  std::fill(_delay.begin(), _delay.end(), 0.f);
  std::fill(_delay_bad.begin(), _delay_bad.end(), 0);
  _transient_gain = 1.f;
  std::fill_n(_prev_r, 4, 1.f), std::fill_n(_prev_q, 4, 0.f), _zi = _zq = 0;
  _held = _dc = _deem = _gain = _last = 0;
  _settle = 500;
  _bad = 0;
  _pos = 0;
  _at = 0;
  _nco = 0;
  // Retain _open, _good, _quiet, _m1/_m2 and _fsc: holes must not restart carrier qualification
  // or erase the subcarrier scan timer.
}

void AudioDemod::set_rate_ppm(double ppm) {
  _step = kMidRate / (kOutRate * (1 + std::clamp(ppm, -1000.0, 1000.0) * 1e-6));
}

void AudioDemod::feed(const std::complex<float> *x, size_t n, std::vector<float> &pcm) {
  while (n > 0) {
    const int m = static_cast<int>(std::min<size_t>(n, kChunk));
    chunk(x, m, pcm);
    x += m;
    n -= m;
  }
}

void AudioDemod::chunk(const std::complex<float> *x, int n, std::vector<float> &pcm) {
  constexpr int kN = Lanes32::kN;
  float r[kChunk + kDiscriminatorOver + kN] = {}, q[kChunk + kDiscriminatorOver + kN] = {};
  float d[kChunk], a[kChunk], b[kChunk];
  std::copy_n(_prev_r, kN, r);
  std::copy_n(_prev_q, kN, q);
  for (int i = 0; i < n; i++) r[kN + i] = x[i].real(), q[kN + i] = x[i].imag();
  std::fill(r + kN + n, r + kN + n + kDiscriminatorOver, r[kN + n - 1]);
  std::fill(q + kN + n, q + kN + n + kDiscriminatorOver, q[kN + n - 1]);
  discriminate<Lanes32>(r + kN, q + kN, n, static_cast<float>(_fs / (2 * M_PI) / 1e6),
                        [](int) KP_LANE_FN { return Lanes32::all(0.f); }, d);
  std::copy_n(r + n, kN, _prev_r);
  std::copy_n(q + n, kN, _prev_q);
  for (int i = 0; i < n; i++) {
    r[i] = d[i] * _cos[_nco];
    q[i] = d[i] * _sin[_nco];
    if (++_nco == _cos.size()) _nco = 0;
  }
  const int na = _i1.run(r, n, a);
  _q1.run(q, n, b);
  const int nb = _i2.run(a, na, r);
  _q2.run(b, na, q);
  for (int i = 0; i < nb; i++) mid(r[i], q[i], pcm);
}

void AudioDemod::mid(float i, float q, std::vector<float> &pcm) {
  const float p = i * i + q * q;
  const float re = i * _zi + q * _zq, im = q * _zi - i * _zq;
  _zi = i, _zq = q;
  if (_settle > 0) {
    _settle--;
    return;
  }
  constexpr float kAlpha = 1.f / 1250;
  const float least = _o.min_level_mhz * _o.min_level_mhz / 4;
  // Detect an impulse against the pre-existing robust power estimate. Never let the impulse
  // contaminate either moment: doing so raises the burst threshold and can freeze the FM hold.
  const bool burst = _m1 > 0.f && p > 6.f * _m1;
  const float estimator_p = burst ? _m1 : p;
  if (_m1 == 0.f) _m1 = estimator_p, _m2 = estimator_p * estimator_p;
  else {
    _m1 += (estimator_p - _m1) * kAlpha;
    _m2 += (estimator_p * estimator_p - _m2) * kAlpha;
  }
  const float spread = _m2 / (_m1 * _m1 + 1e-30f);
  const bool bad = burst || spread > 1.5f || _m1 < least / 2;
  if (_open) {
    // The 10 ms output delay gives this short qualification time to reject isolated discriminator
    // impulses before the affected samples reach playback. A sustained loss still closes quickly.
    _bad = bad ? _bad + 1 : 0;
    if (_bad >= 500) {  // 2 ms at 250 kS/s
      _open = false;
      _good = 0;
      _bad = 0;
    }
  } else {
    _bad = 0;
    _good = spread < 1.3f && _m1 > least && !burst ? _good + 1 : 0;
    if (_good >= 5000) {
      _open = true;
      _bad = 0;
    }
  }
  _quiet = _open ? 0 : _quiet + 1;
  if (_o.scan && _quiet >= 75000) {
    tune(_fsc == 6.5e6 ? 6.0e6 : 6.5e6);
    _quiet = 0;
    _m1 = _m2 = 0;
    _settle = 500;
    return;
  }
  if (!burst && p > 0.1f * _m1)
    _held = std::clamp(static_cast<float>(std::atan2(im, re) * kMidRate / (2 * M_PI) / _o.deviation_hz), -2.f, 2.f);
  _dc += (_held - _dc) * 0.00075f;
  const float ac = _held - _dc;
  float y = 0;
  if (_audio.run(&ac, 1, &y) == 0) return;
  if (_o.deemphasis_s > 0)
    _deem += (y - _deem) * static_cast<float>(1 - std::exp(-1 / (kMidRate * _o.deemphasis_s)));
  else
    _deem = y;
  const float late = _delay[_at];
  const bool late_bad = _delay_bad[_at] != 0;
  _delay[_at] = _deem;
  _delay_bad[_at] = bad ? 1 : 0;
  _at = (_at + 1) % kDelay;
  _gain = std::clamp(_gain + (_open ? 1.f : -1.f) / 500, 0.f, 1.f);
  // The 10 ms delay lets the transient flag travel with its corresponding PCM. Attenuate only
  // the marked interval, with a 1 ms attack/release, instead of passing a click or closing squelch.
  _transient_gain = std::clamp(_transient_gain + (late_bad ? -1.f : 1.f) / 250.f, 0.f, 1.f);
  const float out = std::clamp(late * _gain * _transient_gain, -1.f, 1.f);
  for (; _pos < 1; _pos += _step) pcm.push_back(_last + (out - _last) * static_cast<float>(_pos));
  _pos -= 1;
  _last = out;
}

}  // namespace kp
