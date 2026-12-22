// fpvDROID decoder: a signal's noise out of the level parts of the picture. See noise_filter.h.
#include "noise_filter.h"

#include <cstring>

#include "row_passes.h"

namespace kp {

namespace {

constexpr int kCell = 4;  // a cell's pixels: one vector (cell_sums, drawn_out)

// Each cell's sum, d(x) being pixels x .. x + 3: four cells a pass (n pixels, a multiple of 16). (Whole vectors
// shuffled, not numbers taken out one by one: that is what a phone's core is slow at.)
template <typename D> inline void cell_sums(int n, float *out, D d) {
  for (int x = 0; x < n; x += 16) store4(out + x / kCell, pairs(pairs(d(x), d(x + 4)), pairs(d(x + 8), d(x + 12))));
}

// A number a cell (in: one before the first and one after the last too) drawn out over the pixels x .. x + 3 of a
// cell: they lie 1.5 and 0.5 pixels either side of its middle, so between it and the cell on that side.
inline v4f drawn_out(const float *in, int x) {
  const v4f own = {0.625f, 0.875f, 0.875f, 0.625f}, beside = {0.375f, 0.125f, 0.125f, 0.375f};
  const v4f v = load4(in + x / kCell - 1);
  return own * __builtin_shufflevector(v, v, 1, 1, 1, 1) + beside * __builtin_shufflevector(v, v, 0, 0, 2, 2);
}

}  // namespace

void NoiseFilter::set_std(int n, float fsc) {
  _n = n;
  _m = n / kCell;
  _fsc = fsc;
  const size_t cells = static_cast<size_t>(_m + 2 * kPad);
  for (Cells *c : {&_own, &_above, &_change})
    for (auto *a : {&c->u, &c->v, &c->y}) a->assign(cells, 0.f);
  for (auto &a : _alike) a.assign(cells, 0.f);
  for (auto *a : {&_apart, &_share}) a->assign(cells, 0.f);
  for (auto *a : {&_row, &_out}) a->assign(static_cast<size_t>(n), 0.f);
}

// Each cell's colour becomes the mean of its level neighbours' and its own, and of that kAboveColour is the row above's
// where that row was as bright there and of that colour. What this changes of a cell, drawn out between the cells'
// middles, is added to the pixels: where nothing was alike they are as they were, so a colour that ends at an edge ends
// as sharply as it did, and the colour's fine detail stays.
void NoiseFilter::colour(float *u, float *v, const float *yl, LineNoise noise, bool runs_on) {
  static_assert(kReach + 4 <= kPad);  // (the last four cells' neighbours, and the first's)
  const int m = _m;
  float *cu = _own.u.data() + kPad, *cv = _own.v.data() + kPad, *cy = _own.y.data() + kPad;
  const v4f quarter = all4(1.f / kCell);
  cell_sums(_n, cu, [&](int x) { return quarter * load4(u + x); });
  cell_sums(_n, cv, [&](int x) { return quarter * load4(v + x); });
  cell_sums(_n, cy, [&](int x) { return quarter * load4(yl + x); });
  for (float *a : {cu, cv, cy}) hold_ends(a, m, kPad);
  const v4f one = all4(1.f), zero = all4(0.f), level = all4(1.f / kLevel), other = all4(1.f / (kOther * noise.power));
  const auto alike = [&](v4f y0, v4f u0, v4f v0, v4f y1, v4f u1, v4f v1) __attribute__((always_inline)) {
    const v4f du = u1 - u0, dv = v1 - v0;
    return vmax(one - vabs(y1 - y0) * level, zero) * vmax(one - (du * du + dv * dv) * other, zero);
  };
  // each cell and the one d after it: once for the two of them (from the last four before the first cell on)
  for (int d = 1; d <= kReach; d++) {
    float *w = _alike[static_cast<size_t>(d - 1)].data() + kPad;
    for (int c = -4; c < m; c += 4)
      store4(w + c, alike(load4(cy + c), load4(cu + c), load4(cv + c),  //
                          load4(cy + c + d), load4(cu + c + d), load4(cv + c + d)));
  }
  float *au = _above.u.data() + kPad, *av = _above.v.data() + kPad, *ay = _above.y.data() + kPad;
  float *du = _change.u.data() + kPad, *dv = _change.v.data() + kPad;
  const v4f along = all4(noise.filter), above = all4(runs_on ? noise.filter * kAboveColour : 0.f);
  for (int c = 0; c < m; c += 4) {
    const v4f y0 = load4(cy + c), u0 = load4(cu + c), v0 = load4(cv + c);
    v4f sw = one, su = u0, sv = v0;
    for (int d = 1; d <= kReach; d++) {
      const float *w = _alike[static_cast<size_t>(d - 1)].data() + kPad;
      const v4f before = load4(w + c - d), after = load4(w + c);
      sw += before + after;
      su += before * load4(cu + c - d) + after * load4(cu + c + d);
      sv += before * load4(cv + c - d) + after * load4(cv + c + d);
    }
    const v4f inv = one / sw;
    const v4f hu = u0 + along * (su * inv - u0), hv = v0 + along * (sv * inv - v0);
    const v4f ou = load4(au + c), ov = load4(av + c);
    const v4f k = above * alike(y0, hu, hv, load4(ay + c), ou, ov);
    const v4f nu = hu + k * (ou - hu), nv = hv + k * (ov - hv);
    store4(au + c, nu);
    store4(av + c, nv);
    store4(ay + c, y0);
    store4(du + c, nu - u0);
    store4(dv + c, nv - v0);
  }
  for (float *a : {du, dv}) hold_ends(a, m, 1);
  by_fours(
      _n, [&](int x) { return std::array<v4f, 2>{load4(u + x) + drawn_out(du, x), load4(v + x) + drawn_out(dv, x)}; },
      [&](int x, const std::array<v4f, 2> &q) {
        store4(u + x, q[0]);
        store4(v + x, q[1]);
      });
}

// The row a, each stretch of it moved towards b by share(d), d being the mean square of what is between them over three
// cells; the shares are drawn out between the cells' middles. (out may be b.)
template <typename S> void NoiseFilter::towards(const float *a, const float *b, float *out, S share) {
  float *p = _apart.data() + kPad, *k = _share.data() + kPad;
  cell_sums(_n, p, [&](int x) {
    const v4f d = load4(a + x) - load4(b + x);
    return d * d;
  });
  hold_ends(p, _m, 1);
  const v4f mean = all4(1.f / (3 * kCell));
  by_fours(
      _m, [&](int c) { return share((load4(p + c - 1) + load4(p + c) + load4(p + c + 1)) * mean); },
      [&](int c, v4f s) { store4(k + c, s); });
  hold_ends(k, _m, 1);
  by_fours(
      _n,
      [&](int x) {
        const v4f own = load4(a + x);
        return own + drawn_out(k, x) * (load4(b + x) - own);
      },
      [&](int x, v4f v) { store4(out + x, v); });
}

// First down the field: the row towards the one above (as that one came out of this) where the two differ by no more
// than noise. Then what is left towards its own brightness below the colour band, by as much of what it has over that
// as is noise, to kDetailLeast at most.
const float *NoiseFilter::brightness(const float *y, const float *yl, LineNoise noise, float edge, bool runs_on) {
  const float up = edge / _fsc, power = kDetailNoise * up * up * noise.power;
  const v4f zero = all4(0.f), one = all4(1.f), two = all4(2.f), tiny = all4(1e-12f);
  float *row = _row.data();
  if (runs_on) {
    const v4f most = all4(noise.filter * kAboveShare), per = all4(1.f / (kAboveNoise * power));
    towards(y, row, row, [&](v4f d) { return most * vmin(vmax(two - d * per, zero), one); });
  } else {
    std::memcpy(row, y, _row.size() * sizeof(float));
  }
  const v4f most = all4(noise.filter * (1.f - kDetailLeast)), noisy = all4(noise.filter * power);
  towards(row, yl, _out.data(), [&](v4f d) { return vmin(noisy / vmax(d, tiny), most); });
  return _out.data();
}

}  // namespace kp
