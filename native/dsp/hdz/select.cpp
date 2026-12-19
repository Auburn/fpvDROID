#include "select.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace hdz {

AntennaSelect::AntennaSelect() {
  for (int i = 0; i < kFft; i++) win_[i] = float(0.5 - 0.5 * std::cos(2 * M_PI * i / kFft));
  for (int k = 0; k < kFft / 2; k++) tw_[k] = std::polar(1.f, float(-2 * M_PI * k / kFft));
  for (int i = 0; i < kFft; i++)
    for (int bit = 1, j = kFft / 2; bit < kFft; bit <<= 1, j >>= 1) rev_[i] |= i & bit ? j : 0;
}

void AntennaSelect::process(int16_t *a, int16_t *b, size_t pairs, bool locked, float reading_db) {
  prep_.process(b, pairs);
  while (pairs) {
    const int m = int(std::min<size_t>(pairs, size_t(BLOCK - fill_)));
    const int16_t *in[2] = {a, b};
    const int spec = block_n_ % kFloorEvery == 0 ? kSpec : 0;  // pairs of this block the floor reads
    for (int t = 0; t < 2; t++) {
      const int16_t *x = in[t];
      int32_t si = 0, sq = 0;
      int64_t sp = 0;
      for (int i = 0, ms = std::clamp(STAT - fill_, 0, m); i < ms; i++) {
        si += x[2 * i], sq += x[2 * i + 1];
        sp += int64_t(x[2 * i]) * x[2 * i] + int64_t(x[2 * i + 1]) * x[2 * i + 1];  // (two full-scale squares overflow 32 bits)
      }
      si_[t] += si, sq_[t] += sq, sp_[t] += sp;
      for (int i = 0, ms = std::clamp(spec - fill_, 0, m); i < ms; i++)
        spec_in_[t][fill_ + i] = std::complex<float>(x[2 * i], x[2 * i + 1]);
    }
    const int16_t *x = in[sel_];
    const int di = di_[sel_], dq = dq_[sel_];
    for (int i = 0; i < m; i++) {
      a[2 * i] = int16_t(std::clamp(x[2 * i] - di, -32768, 32767));
      a[2 * i + 1] = int16_t(std::clamp(x[2 * i + 1] - dq, -32768, 32767));
    }
    fill_ += m;
    if (fill_ == BLOCK) block_done(locked, reading_db);
    a += 2 * m, b += 2 * m, pairs -= size_t(m);
  }
}

// The block's spectrum of each antenna (kSpec / kFft windowed FFTs), into the smoothed bins; the floors from them.
void AntennaSelect::read_floors() {
  static constexpr int kFrames = kSpec / kFft;
  float w2 = 0;
  for (float w : win_) w2 += w * w;
  const float scale = 1.f / (w2 * kFrames);  // a bin of white noise: the power of a pair, as pw_ counts it
  for (int t = 0; t < 2; t++) {
    float blk[kFft] = {};
    for (int f = 0; f < kFrames; f++) {
      std::complex<float> x[kFft];
      for (int i = 0; i < kFft; i++) x[rev_[i]] = spec_in_[t][f * kFft + i] * win_[i];  // bit-reversed, windowed
      for (int h = 1; h < kFft; h <<= 1)
        for (int i = 0; i < kFft; i += 2 * h)
          for (int k = 0; k < h; k++) {
            const std::complex<float> u = x[i + k], v = x[i + k + h] * tw_[k * (kFft / (2 * h))];
            x[i + k] = u + v, x[i + k + h] = u - v;
          }
      for (int k = 0; k < kFft; k++) blk[k] += std::norm(x[k]) * scale;
    }
    for (int k = 0; k < kFft; k++) bins_[t][k] = floors_ ? bins_[t][k] + kFloorSmooth * (blk[k] - bins_[t][k]) : blk[k];
  }
  floors_ = true;
  // each antenna's own quietest bins, away from 0 Hz (the adapter's offset and DC canceller) and the edges. (Its own:
  // bins chosen by the two together are chosen by the louder path's noise, and its floor reads low against the other's)
  for (int t = 0; t < 2; t++) {
    std::array<int, kFft> cand;
    int n = 0;
    for (int k = 0; k < kFft; k++) {
      const int f = k < kFft / 2 ? k : k - kFft;  // the bin's frequency, in bins
      if (std::abs(f) > kDcBins && f > -kFft / 2 + kEdgeBins && f < kFft / 2 - kEdgeBins) cand[n++] = k;
    }
    std::nth_element(cand.begin(), cand.begin() + kQuiet, cand.begin() + n,
                     [&](int x, int y) { return bins_[t][x] < bins_[t][y]; });
    double s = 0;
    for (int j = 0; j < kQuiet; j++) s += bins_[t][cand[j]];
    floor_[t] = s / kQuiet;
  }
}

double AntennaSelect::over_floor_db(int t) const {
  return floor_[t] > 0 && pw_[t] > 0 ? 10 * std::log10(pw_[t] / floor_[t]) : 0;
}

void AntennaSelect::block_done(bool locked, float reading_db) {
  const bool first = blocks_ == 0;
  const int k = blocks_ = std::min(blocks_ + 1, 64);
  for (int t = 0; t < 2; t++) {
    const double mean_i = double(si_[t]) / STAT, mean_q = double(sq_[t]) / STAT;
    const double p = double(sp_[t]) / STAT - mean_i * mean_i - mean_q * mean_q;
    mi_[t] += (mean_i - mi_[t]) / k, mq_[t] += (mean_q - mq_[t]) / k;
    di_[t] = int(std::lround(mi_[t])), dq_[t] = int(std::lround(mq_[t]));
    pw_[t] = first ? p : pw_[t] + kSmooth * (p - pw_[t]);
    si_[t] = sq_[t] = sp_[t] = 0;
  }
  if (block_n_++ % kFloorEvery == 0) read_floors();
  // each antenna's power over its own floor (a dead path's, all zeros: none)
  double over[2];
  for (int t = 0; t < 2; t++) over[t] = pw_[t] / std::max(floor_[t], 1.0);
  static const double step = std::pow(10.0, kStepDb / 10.0);
  if ((!locked || reading_db < kWeakDb) && over[!sel_] > step * over[sel_]) sel_ = !sel_, switches_++;
  fill_ = 0;
}

}  // namespace hdz
