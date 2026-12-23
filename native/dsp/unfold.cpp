// fpvDROID front end: the folded 5 MS/s stream of a USB 2 link unfolded. See unfold.h.
#include "unfold.h"

#include <algorithm>
#include <cmath>

#include "log.h"

namespace kp {

namespace {
constexpr float kFold = 5.f;       // MHz: what a sample's frequency is known but for multiples of
constexpr double kNtsc = 5e6 * 63.5556e-6, kPal = 5e6 * 64e-6;  // a line, samples
constexpr int kAhead = 5;          // lines read before one is unfolded: the field sync is seen coming
// x into [lo, lo + kFold)
float into(float x, float lo) { return x - kFold * std::floor((x - lo) / kFold); }
cf turn(float mhz) { return std::polar(1.f, static_cast<float>(2 * M_PI) * mhz / kFold); }
float mhz_of(cf z) { return std::arg(z) * kFold / static_cast<float>(2 * M_PI); }
}  // namespace

Unfolder::Unfolder(double carrier) : _lowest(static_cast<float>(carrier) - 3.2f - kFold / 2) {
  // the stream's samples as impulses at kUp times the rate through this: flat to 2.1 MHz with the mean over a sample
  // that each frequency is (0.2 us) evened out, nothing from 2.5
  for (int u = 0; u < kUp; u++)
    for (int k = 0; k < kTaps; k++) {
      // (a sample's frequency is the mean of the 0.2 us up to it, so its place is half a sample before: kDelay has it)
      const double at = (kTaps / 2 - k) + static_cast<double>(u) / kUp;  // from that sample to the output, samples
      const double t = at / (kFs * 1e-6);                                  // us
      double a = 0;
      for (double f = 0.01; f < 2.5; f += 0.02) {
        const double box = std::sin(M_PI * f * 0.2) / (M_PI * f * 0.2);
        a += 2 * std::min(1.0, (2.5 - f) / 0.4) / box * std::cos(2 * M_PI * f * t) * 0.02;
      }
      const double w = std::fabs(at) < 8.25 ? 0.5 + 0.5 * std::cos(M_PI * at / 8.25) : 0;
      _fir[u][k] = static_cast<float>(a / (kFs * 1e-6) * w);
    }
}

void Unfolder::restart() {
  for (auto *v : {&_d, &_zr, &_zi, &_v}) v->clear();
  _holes.clear();
  _base = _done = _sent = _tried = 0;
  _prev = {1, 0};
  _period = 0;
  _broad = 0;
  _st.locked = false;
}

// lines from `from` on averaged a period apart, and the sync looked for in that: everywhere (reach < 0), or up to `reach`
// samples from `around`.
Unfolder::Found Unfolder::survey(size_t from, double period, int lines, double around, int reach) const {
  const int n = static_cast<int>(period);
  std::vector<cf> m(2 * n + 1);  // twice over, as sums up to each place
  for (int l = 0; l < lines; l++) {
    const size_t at = from - _base + static_cast<size_t>(std::lround(l * period));
    for (int i = 0; i < n; i++) m[i + 1] += cf(_zr[at + i], _zi[at + i]);
  }
  for (int i = 0; i < n; i++) m[n + i + 1] = m[i + 1];
  for (int i = 0; i < 2 * n; i++) m[i + 1] = m[i] + m[i + 1] / static_cast<float>(lines);
  const auto mean = [&](int a, int b) { return (m[b] - m[a]) / static_cast<float>(b - a); };
  Found best;
  for (int p = 0; p < n; p++) {
    if (reach >= 0) {
      const double off = std::remainder(static_cast<double>(from) + p - around, period);
      if (std::fabs(off) > reach) continue;
    }
    const int s = p < 8 ? p + n : p;  // (room before it)
    if (s + 46 > 2 * n) continue;
    const cf t = mean(s + 2, s + kSync - 2), b = mean(s + kSync + 4, s + kSync + 20), f = mean(s - 6, s - 1);
    const float up = into(mhz_of(b * std::conj(t)), 0), porch = mhz_of(f * std::conj(b));
    if (up < 1.2f || up > 3.4f || std::fabs(porch) > 0.6f) continue;
    const float sure = std::min({std::abs(t), std::abs(b), std::abs(f)});
    if (sure > best.sure) best = {static_cast<double>(from) + p, mhz_of(t), up, sure};
  }
  if (best.sure <= 0) return best;
  // its edge between two samples: where the average is half way down
  const cf half = turn(best.tip + best.up / 2);
  const int p0 = static_cast<int>(best.at - static_cast<double>(from));
  const int s = p0 < 8 ? p0 + n : p0;
  float last = 0;
  for (int i = s - 4; i <= s + 4; i++) {
    const float over = mhz_of((m[i + 1] - m[i]) * std::conj(half));
    if (i > s - 4 && last > 0 && over <= 0 && last - over < kFold / 2) {
      best.at += i - s - over / (over - last) + 0.5;
      break;
    }
    last = over;
  }
  return best;
}

// The lines looked for in what has come since the last look. Three stretches of 48 lines must have the sync on one line
// of places, at one level.
bool Unfolder::acquire() {
  constexpr int kLines = 48, kParts = 3;
  const size_t need = static_cast<size_t>(kPal * kLines * kParts) + 400;
  const size_t end = _base + _d.size();
  if (end < std::max(_tried, _base) + need) return false;
  const size_t from = end - need;
  _tried = end - need / 2;
  _st.surveys++;
  double best = 0;
  for (const double nominal : {kNtsc, kPal}) {
    Found f[kParts];
    const size_t part = static_cast<size_t>(std::lround(nominal * kLines));
    float sure = 1;
    for (int i = 0; i < kParts; i++) {
      f[i] = survey(from + i * part, nominal, kLines, 0, -1);
      sure = std::min(sure, f[i].sure);
    }
    const double a = std::remainder(f[1].at - f[0].at, nominal), b = std::remainder(f[2].at - f[1].at, nominal);
    const auto level = [&](int i, int j) { return std::fabs(std::remainder(f[i].tip - f[j].tip, kFold)); };
    if (sure < 0.35f || sure <= best) continue;
    if (std::fabs(a) > 4 || std::fabs(a - b) > 2 || level(0, 1) > 0.5f || level(1, 2) > 0.5f) continue;
    best = sure;
    _period = nominal + (a + b) / 2 / kLines;
    _at = f[2].at;
    _tip = into(f[2].tip, _lowest);
    _up = (f[0].up + f[1].up + f[2].up) / 3;
  }
  if (best <= 0) return false;
  while (_at < static_cast<double>(_done) + 8) _at += _period;
  while (_at - _period >= static_cast<double>(_done) + 8) _at -= _period;
  _since = _poor = 0;
  _broad = 0;
  _st.found++;
  KP_LOGI("unfold: lines found, %.3f us each, tip %.2f MHz, blank %.2f over it, sure %.2f", _period / 5, _tip, _up, best);
  return true;
}

// The lines followed: the last ones' average again, near where they are thought to be.
void Unfolder::track() {
  constexpr int kLines = 24;
  const double back = _at - (kLines - 1) * _period - 40;
  if (back < static_cast<double>(_base)) return;
  const size_t from = static_cast<size_t>(back);
  const Found f = survey(from, _period, kLines, _at, 6);
  if (f.sure < 0.3f) {
    _poor++;
    return;
  }
  _poor = 0;
  // (its place is that of the lines' middle, half of them ago)
  const double off = std::remainder(f.at - _at, _period);
  _at += 0.5 * off;
  _period += 0.02 * off / 8;
  _tip += 0.3f * static_cast<float>(std::remainder(f.tip - _tip, kFold));
  _up += 0.3f * (f.up - _up);
  // the tip's noise, by how far the angles there lie apart
  float r = 0;
  int cnt = 0;
  const cf t = std::conj(turn(_tip));
  for (int l = 0; l < kLines; l += 2) {
    const size_t at = static_cast<size_t>(f.at + l * _period) - _base + 4;
    if (at + kSync - 8 > _d.size()) break;
    for (int i = 0; i < kSync - 8; i++, cnt++) r += _zr[at + i] * t.real() - _zi[at + i] * t.imag();
  }
  if (!cnt) return;
  const float alike = std::clamp(r / static_cast<float>(cnt), 0.05f, 1.f);
  _noise = std::sqrt(std::max(0.f, -2 * std::log(alike))) * kFold / static_cast<float>(2 * M_PI);
}

// A line of the field sync: at the tip where its back porch would be.
bool Unfolder::broad(double at) const {
  const size_t a = static_cast<size_t>(at) - _base + kSync + 4;
  const cf t = turn(_tip), b = turn(_tip + _up);
  float is_tip = 0, is_blank = 0;
  for (size_t i = a; i < a + 17; i++) {
    is_tip += _zr[i] * t.real() + _zi[i] * t.imag();
    is_blank += _zr[i] * b.real() + _zi[i] * b.imag();
  }
  return is_tip > 17 * 0.4f && is_tip > is_blank + 17 * 0.6f;
}

// A line, from its sync at `at` to the next one's.
void Unfolder::line(double at, double next) {
  const size_t a = static_cast<size_t>(std::lround(at)) - 3, e = static_cast<size_t>(std::lround(next)) - 3;
  const float low = _tip - (kFold - 1.6f * _up) / 2;  // for what lies between the tip and a little over blank
  const auto sync_range = [&](size_t from, size_t to) {
    for (size_t i = from; i < to; i++) _v[i - _base] = into(_d[i - _base], low);
  };
  // _broad: bit kAhead is this line. The field sync's equalizing pulses are the three lines and a half before its broad
  // ones, and after them
  const uint32_t after = (_broad >> 1) & ((1u << (kAhead - 1)) - 1) & 0xFu;  // the four lines to come (bit 3: the next)
  const uint32_t before = (_broad >> (kAhead + 1)) & 0xFu;                   // the four gone by (bit 0: the last)
  const bool self = (_broad >> kAhead) & 1;
  if (self || (after & 0xEu) || (before & 0x7u)) return sync_range(a, e);
  const size_t half = a + (e - a) / 2;
  const size_t s = a + 3 + kSync + 2;
  sync_range(a, s);
  if (before & 8u) {  // the last half line after them
    sync_range(s, half);
    return settle(half, e, e - a);
  }
  if (after & 1u) {
    settle(s, half, e - a);
    return sync_range(half, e);
  }
  settle(s, e, e - a);
}

// The picture's samples [from, to): each its folded frequency put over black, or that and 5 MHz. The cheapest way
// through, by costs, from black (the porch) to black, two samples at a time looked back on.
void Unfolder::settle(size_t from, size_t to, size_t before) {
  const Costs &c = costs;
  const float blank = _tip + _up, room = std::clamp(c.margin + 3 * _noise, 0.6f, 1.2f);
  const float lo = blank - room, white = blank + c.most, camera = blank + 2.7f * _up;
  const size_t n = to - from;
  _back.resize(4 * n);
  const float *d = &_d[from - _base];
  float *v = &_v[from - _base];
  const bool line = from >= _base + before + 1 && from - before - 1 >= _base;
  const float *up = line ? v - before : nullptr;
  float cost[4] = {0, 1e9f, 1e9f, 1e9f};  // of the last two samples' choices: before * 2 + now
  float g1 = blank, g2 = blank;           // the lower values of the two samples before
  const float black = blank - c.margin - c.noisy * _noise;
  for (size_t i = 0; i < n; i++) {
    const float g = into(d[i], lo);
    float own[2];
    for (int k = 0; k < 2; k++) {
      const float x = g + kFold * k;
      own[k] = std::max(0.f, black - x) * c.under + std::max(0.f, x - white - _noise) * c.over + (x > camera ? c.text : 0) +
               c.bright * static_cast<float>(k);
      if (line) {
        const float off = std::min({std::fabs(x - up[i]), std::fabs(x - up[i - 1]),
                                    i + 1 < before ? std::fabs(x - up[i + 1]) : 1e9f});
        own[k] += c.line * std::min(off, c.line_most);
      }
    }
    float now[4];
    for (int b = 0; b < 2; b++)
      for (int k = 0; k < 2; k++) {
        const float x = g + kFold * k, y = g1 + kFold * b, s1 = x - y;
        const float to_here = own[k] + std::min(c.step * std::fabs(s1), c.step * c.step_most);
        float least = 1e30f;
        uint8_t way = 0;
        for (int a = 0; a < 2; a++) {
          const float s0 = y - (g2 + kFold * a);
          const float w = cost[a * 2 + b] + c.bend * std::min(std::fabs(s1 - s0), c.bend_most);
          if (w < least) least = w, way = static_cast<uint8_t>(a);
        }
        now[b * 2 + k] = least + to_here;
        _back[4 * i + b * 2 + k] = way;
      }
    std::copy(now, now + 4, cost);
    g2 = g1, g1 = g;
  }
  int q = cost[0] <= cost[2] ? 0 : 2;  // it ends at black
  if (n == 0) return;
  for (size_t i = n; i-- > 0;) {
    const int k = q & 1, b = q >> 1;
    v[i] = into(d[i], lo) + kFold * static_cast<float>(k);
    q = _back[4 * i + q] * 2 + b;
  }
}

// Without lines to go by: a level, in which the decoder finds no sync (in what is folded it can find one upside down).
void Unfolder::raw(size_t to) {
  for (; _done < to; _done++) _v[_done - _base] = _lowest + kFold;
}

void Unfolder::push(const cf *x, size_t n, size_t lost, std::vector<float> &out, std::vector<Demodulated::Stretch> &holes) {
  const size_t first = _base + _d.size();
  if (lost) _holes.push_back({first, first + lost});
  _d.reserve(_d.size() + lost + n), _zr.reserve(_d.capacity()), _zi.reserve(_d.capacity());
  for (size_t i = 0; i < lost; i++) _d.push_back(0), _zr.push_back(0), _zi.push_back(0);
  for (size_t i = 0; i < n; i++) {
    const cf p = x[i] * std::conj(_prev);
    _prev = x[i];
    const float a = std::abs(p), k = a > 0 ? 1 / a : 0;
    _zr.push_back(p.real() * k), _zi.push_back(p.imag() * k);
    _d.push_back(std::arg(p) * kFold / static_cast<float>(2 * M_PI));
  }
  _v.resize(_d.size());
  const size_t end = _base + _d.size(), goal = end > kDelay - 200 ? end - (kDelay - 200) : 0;  // to be unfolded by now
  if ((_period <= 0 || _poor > 12) && acquire()) raw(std::min<size_t>(static_cast<size_t>(std::lround(_at)) - 3, end));
  while (_period > 0) {
    const double ahead = _at + kAhead * _period;
    if (ahead + _period + 60 >= static_cast<double>(end)) break;
    _broad = _broad << 1 | broad(ahead);
    line(_at, _at + _period);
    _done = static_cast<size_t>(std::lround(_at + _period)) - 3;
    _at += _period;
    if (++_since >= 8) _since = 0, track();
  }
  if (_period <= 0) raw(goal);
  _st.locked = _period > 0 && _poor <= 12;
  _st.tip = _tip, _st.blank = _tip + _up, _st.period = _period;
  // out: as many as came in
  const size_t sent = _sent, at = out.size();
  emit(sent + lost + n, out);
  for (const auto &h : _holes) {
    const size_t a = std::max(h.from + kDelay, sent), b = std::min(h.to + kDelay, _sent);
    if (a < b) holes.push_back({at + (a - sent) * kUp, at + (b - sent) * kUp});
  }
  while (!_holes.empty() && _holes.front().to + kDelay <= _sent) _holes.erase(_holes.begin());
  trim();
}

// The output up to the stream's sample `to`, kDelay late.
void Unfolder::emit(size_t to, std::vector<float> &out) {
  const size_t n = to - _sent, at = out.size();
  _in.assign(n + kTaps - 1, 0.f);  // _v from kTaps / 2 before the first one out (nothing before the stream began)
  const long first = static_cast<long>(_sent) - static_cast<long>(kDelay) - kTaps / 2, base = static_cast<long>(_base);
  for (long k = std::max(first, base); k < std::min(first + static_cast<long>(_in.size()), static_cast<long>(_done)); k++)
    _in[static_cast<size_t>(k - first)] = _v[static_cast<size_t>(k - base)];
  out.resize(at + n * kUp);
  float *o = out.data() + at;
  const float *in = _in.data();
  for (size_t i = 0; i < n; i++)
    for (int u = 0; u < kUp; u++) {
      float a = 0;
      for (int k = 0; k < kTaps; k++) a += in[i + k] * _fir[u][k];
      o[i * kUp + u] = a;
    }
  _sent = to;
}

void Unfolder::trim() {
  const size_t keep = 60 * 320 * 3;  // what acquire() may still look at
  if (_d.size() < 2 * keep) return;
  const size_t cut = std::min(_d.size() - keep, _sent > kDelay + 100 ? _sent - kDelay - 100 - _base : 0);
  for (auto *v : {&_d, &_zr, &_zi, &_v}) v->erase(v->begin(), v->begin() + static_cast<long>(cut));
  _base += cut;
}

}  // namespace kp
