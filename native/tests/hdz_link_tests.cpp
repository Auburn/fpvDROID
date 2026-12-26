// kp_hdz_link_tests: what the HDZero front end reads off the carriers of a symbol, each part by itself on made-up carriers
// (ctest: "hdz_link"): the noise two antennas share and their weights (dsp/hdz/mrc.h), and which symbols are the two
// known sequences (dsp/hdz/sequences.h). The channel from the scattered pilots is kp_hdz_rules_tests', the decoder as a
// whole on the synthetic transmitter kp_hdz_tests'.
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <random>
#include <vector>

#include "hdz_tests.h"
#include "mrc.h"
#include "sequences.h"

// The noise two antennas share, read from the empty carriers (mrc.h SharedNoiseMeter): how alike it is, a line along the
// band, and the delay between the paths, half a sample to the nearest; noise of their own reads as nothing shared; and
// a transmitter on one group of the empty carriers, on both antennas alike, is not taken for it, nor what is loud on the
// carriers at the adapter's DC.
static void the_noise_two_antennas_share() {
  using cf = std::complex<float>;
  std::mt19937 rng(7);
  std::normal_distribution<float> nd(0, 1);
  // the worst error of the coherence on the band's carriers, read from 256 symbols of made-up noise
  const auto worst = [&](cf mid, cf slope, double delay, bool other, float dc = 200) {
    hdz::SharedNoiseMeter meter;
    const auto alike = [&](int k) { return (mid + slope * float(k)) * cf(std::polar(1.0, 2 * M_PI * delay * k / 1024)); };
    cf a[hdz::SharedNoiseMeter::kBins], b[hdz::SharedNoiseMeter::kBins];
    for (int s = 0; s < 256; s++) {
      for (int i = 0; i < hdz::SharedNoiseMeter::kBins; i++) {
        const int bin = hdz::SharedNoiseMeter::bins()[size_t(i)], k = (bin < 512 ? bin : bin - 1024) - 1;
        const cf c = alike(k), n(nd(rng), nd(rng)), own(nd(rng), nd(rng));
        a[i] = n * 30.0f, b[i] = (std::conj(c) * n + std::sqrt(std::max(0.0f, 1 - std::norm(c))) * own) * 20.0f;
        if (other && k >= 456 && k <= 477) a[i] += 300.0f, b[i] += cf(0, 200.0f);
        if (std::abs(float(k) - dc) < 2) a[i] *= 3, b[i] = own * 60.0f;
      }
      meter.symbol(a, b, dc);
    }
    const hdz::SharedNoise &r = meter.now();
    float w = 0;
    for (int k = -444; k <= 444; k++)
      w = std::max(w, std::abs((r.mid + r.slope * float(k)) * std::polar(1.0f, r.turn * float(k)) - alike(k)));
    return w;
  };
  // Every group loud on one antenna or the other: nothing is taken for shared (and no number breaks)
  {
    hdz::SharedNoiseMeter meter;
    cf a[hdz::SharedNoiseMeter::kBins], b[hdz::SharedNoiseMeter::kBins];
    for (int i = 0; i < hdz::SharedNoiseMeter::kBins; i++) {  // (the carriers under the centre on A, those over it on B)
      const bool under = hdz::SharedNoiseMeter::bins()[size_t(i)] > 512;
      a[i] = under ? 10 : 1, b[i] = under ? 1 : 10;
    }
    for (int s = 0; s < 64; s++) meter.symbol(a, b, 200);
    CHECK(meter.now().reading == 2 && meter.now().mid == cf{} && meter.now().slope == cf{});
  }
  const float line = worst({0.5f, 0.3f}, {2e-4f, 0}, 0, false), delayed = worst({-0.4f, 0.3f}, {}, 4, false);
  const float none = worst({}, {}, 0, false), other = worst({0.5f, 0.3f}, {}, 0, true);
  const float at_dc = worst({0.5f, 0.3f}, {}, 0, false, -3.5f);
  std::printf("the coherence read, the worst error: %.3f, with a delay %.3f, nothing shared %.3f, another transmitter %.3f, "
              "the DC in the centre %.3f\n", line, delayed, none, other, at_dc);
  CHECK(line < 0.06f && delayed < 0.06f && none < 0.06f && other < 0.06f && at_dc < 0.06f);
}

// Two antennas' weights (mrc.h): the signal comes out of the two at its size, whatever the channels, and the noise the
// least it can be, h' R^-1 h its inverse, which each carrier's cells are told to have (`share`), near enough; an antenna
// whose input is dead gives nothing and takes nothing; two that read as one and the same, noise and all, still give the
// signal.
static void the_weights_of_two_antennas() {
  using cd = std::complex<double>;
  static hdz::Channel ch[2];
  static hdz::Gains g[2];
  static float share[hdz::Channel::N];
  const auto gain = [&](int a, size_t j) { return cd(g[a].re[j], g[a].im[j]); };
  std::mt19937 rng(5);
  std::normal_distribution<float> nd(0, 100);
  for (int run = 0; run < 3; run++) {
    const bool dead = run == 1, twins = run == 2;
    ch[0].power = ch[1].power = 0;
    for (size_t j = 0; j < hdz::Channel::N; j++)
      for (int a = 0; a < 2; a++) {
        ch[a].re[j] = dead && a ? 0 : twins && a ? ch[0].re[j] : nd(rng), ch[a].im[j] = dead && a ? 0 : twins && a ? ch[0].im[j] : nd(rng);
        ch[a].power += (ch[a].re[j] * ch[a].re[j] + ch[a].im[j] * ch[a].im[j]) / float(hdz::Channel::N);
      }
    const float noise[2] = {900, dead ? 0.f : twins ? 900.f : 2500.f};
    hdz::SharedNoise shared;
    shared.mid = twins ? 0.95f : std::complex<float>(0.3f, -0.5f), shared.slope = twins ? 0.0f : 3e-4f, shared.turn = twins ? 0.0f : 0.01f;
    shared.reading = 1;
    hdz::Mrc mrc;
    mrc.weigh(ch, noise, shared, g, share);
    double off = 0, more = 0, least_told = 1e30, most_told = 0;  // (told: the real noise against `share`)
    for (size_t j = 0; j < 889; j++) {
      const double k = double(j) - 444;
      const cd h0(ch[0].re[j], ch[0].im[j]), h1(ch[1].re[j], ch[1].im[j]);
      off = std::max(off, std::abs(gain(0, j) * h0 + gain(1, j) * h1 - double(hdz::kPilotSize)));
      if (dead || twins) continue;
      // (as the weights take it: what is shared counts by how far the signal is over the noise)
      const double over = (ch[0].power / 900 + ch[1].power / 2500) / (hdz::SharedNoise::kClear * 16 / 9);
      const cd c = (cd(shared.mid) + cd(shared.slope) * k) * std::polar(1.0, 0.01 * k) * std::sqrt(900.0 * 2500) / (1 + over * over);
      const double noise_out = std::norm(gain(0, j)) * 900 + std::norm(gain(1, j)) * 2500 + 2 * std::real(gain(0, j) * c * std::conj(gain(1, j)));
      const double least = (900 * 2500 - std::norm(c)) / (std::norm(h0) * 2500 + std::norm(h1) * 900 - 2 * std::real(std::conj(h0) * c * h1));
      more = std::max(more, noise_out / (least * 16 / 9) - 1);
      const double told = (noise_out + hdz::kFloor) / share[j];
      least_told = std::min(least_told, told), most_told = std::max(most_told, told);
    }
    CHECK(off < 1e-3);
    CHECK(more < 1e-3);
    CHECK(dead || twins || most_told < 1.6 * least_told);  // (how much they share changes along the band: that is left out)
    if (dead) CHECK(std::abs(gain(1, 100)) < 1e-3 * std::abs(gain(0, 100)));
  }
}

// The symbols without cells, told by their sequences (sequences.h): the fill and the sync at 3 dB more noise than signal,
// each for itself, also with the phase a turn and a half off from one end of the band to the other (a channel estimate a
// fade has left behind). Symbols of cells are neither, whatever the cells: at random, all alike, a few in turn; nor is
// noise.
static void the_two_known_symbols() {
  using cf = std::complex<float>;
  std::mt19937 rng(11);
  std::normal_distribution<float> nd(0, 1);
  std::uniform_int_distribution<unsigned> any(0, 15);
  std::vector<cf> z(896);
  const auto what = [&] { return hdz::sequence_of(reinterpret_cast<const float *>(z.data())); };
  int missed = 0, taken = 0;
  for (int run = 0; run < 400; run++) {
    const bool sync = run & 1;
    const float turn = run & 2 ? float(3 * M_PI / 889) : 0, noise = 1.1547f;  // (of each axis: 3 dB over the points)
    // (the sign outside of polar(): of a size under 0 Apple's library makes no number)
    for (size_t c = 0; c < 889; c++) z[c] = (sync ? hdz::kSync : hdz::kFill)[c] * std::polar(1.1547f, turn * float(c)) + noise * cf(nd(rng), nd(rng));
    missed += what() != (sync ? hdz::Sequence::Sync : hdz::Sequence::Fill);
  }
  const hdztx::Layout &L = hdztx::layout();
  for (int run = 0; run < 4000; run++) {
    const int ph = run % 4, kind = run / 4 % 4;  // cells at random, all alike, three in turn; noise
    const unsigned few[3] = {any(rng), any(rng), any(rng)};
    for (size_t c = 0; c < 889; c++) {
      const unsigned cell = kind == 0 ? any(rng) : few[kind == 1 ? 0 : c % 3];
      z[c] = kind == 3 ? cf(nd(rng), nd(rng)) : hdztx::qam(cell ^ L.gx[ph][c + 69]);
    }
    taken += what() != hdz::Sequence::None;
  }
  CHECK(missed == 0);
  CHECK(taken == 0);
}

int main() {
  the_noise_two_antennas_share();
  the_weights_of_two_antennas();
  the_two_known_symbols();
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
