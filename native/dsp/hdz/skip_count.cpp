#include "skip_count.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "doubt.h"
#include "symbol_kind.h"

namespace hdz {

namespace {
// movable(): a taken symbol goes when it lies this much like one without cells; one passed over comes back only
// when it lies less like one than this. alike(): two symbols lying within this of each other.
constexpr float DROP_HOW = 0.15f, TAKE_HOW = 0.3f, ALIKE = 0.2f;
}  // namespace

// Whether settle() may move a doubtful symbol: take one that was taken out, or one passed over back. How many symbols
// without cells a frame has varies, so the count alone is no reason: the symbol must also look like the other kind.
// One without cells has its points on the axes (how 1.0; a picture symbol -0.9) and is 1.3 x as loud as its
// neighbours (a picture symbol 1.0). MEASURED (apoorv1in/fpvDROID, S25 Ultra, 2026-12-15, rec-072622 and rec-204034):
// by the count alone picture symbols in noise were taken out (how -0.19 .. -0.03), and symbols taken back that were
// loud ones, the frame noise from there down. And one taken back must lie more like a picture symbol than like one
// without cells (TAKE_HOW): in 540p90 the header's kind at the picture's first symbol (38) comes in some frames and not
// in others, and is barely louder than its neighbours (1.08 .. 1.12); taken back by its loudness alone, the frame's
// every cell went a symbol off (kp_hdz_tests two_starts_as_recorded at 8 dB). A lost symbol may go either way.
bool SkipCount::movable(const Doubtful &d) {
  if (!d.len) return false;
  if (d.took == Took::Lost) return true;
  const bool loud = d.loud > SymbolKinds::LOUDER;
  return taken(d) ? d.how > DROP_HOW || loud : !loud && d.how < TAKE_HOW;
}

bool SkipCount::alike(const Doubtful &a, const Doubtful &b) {
  return taken(a) == taken(b) && std::fabs(a.how - b.how) < ALIKE;
}

void SkipCount::doubtful(const Doubtful &d, const uint8_t *cells) {
  skips_ += !taken(d);
  if (unsure_.size() == UNSURE) return;
  unsure_.push_back({d, uint32_t(spare_.size()), false, 0, 0});
  if (!taken(d)) spare_.insert(spare_.end(), cells, cells + d.len);
  // firm(): a symbol that may move holds the cells from its own on, and from those of the first before it that lies
  // like it (the symbols come in order: the first such is the one whose cells come first)
  if (!movable(d)) return;
  hold_ = std::min<size_t>(hold_, d.at);
  for (const Entry &e : unsure_) {
    if (e.d.at >= hold_) break;
    if (alike(e.d, d)) hold_ = e.d.at;
  }
}

bool SkipCount::settle(uint8_t *cells, size_t &n_cells, size_t room, bool rhythm) {
  settled_ = true;
  // The count most of the last frames had: a doubtful symbol is mostly judged right, so every frame has its say.
  past_[past_n_++ % SEEN] = skips_;
  const int seen = std::min(past_n_, SEEN);
  for (int i = 0; i < seen; i++)
    if (std::count(past_, past_ + seen, past_[i]) >= SEEN / 2 + 1) expect_ = past_[i];
  if (unsure_.empty() || expect_ < 0 || skips_ == expect_) return true;

  // Which symbols to move: one too few passed over, and a taken one goes (the one lying most like a symbol without
  // cells); one too many, and one passed over comes back (the one lying least like one).
  const bool drop = skips_ < expect_;
  bool whole = true;
  size_t size = n_cells;  // the cells there will be
  while (skips_ != expect_) {
    Entry *best = nullptr;
    for (Entry &e : unsure_)
      if (!e.moved && taken(e.d) == drop && movable(e.d) &&
          (!best || (drop ? e.d.how > best->d.how : e.d.how < best->d.how)))
        best = &e;
    // Nothing doubtful that way, though the count is wrong: the picture's first piece is as likely the one that was
    // missed (its start found a symbol late, after a new lock), and then no cell is in its place. On the frames'
    // rhythm the frame began where it should: the cells stay as they are.
    if (!best) {
      if (rhythm) break;
      n_cells = 0;
      return false;
    }
    // Lost symbols' cells differ in number by their pilot phase, and which of them was the one without cells is not
    // known: the wrong one taken out leaves everything after it some cells off. The cells are in place up to the
    // first symbol that may move.
    if (drop && best->d.took == Took::Lost)
      for (const Entry &e : unsure_)
        if (!e.moved && e.d.took == Took::Lost && e.d.len != best->d.len) {
          n_cells = std::min(n_cells, hold_);
          return false;
        }
    if (!drop && size + best->d.len > room) {  // (no room for it: the frame is given as far as it goes)
      whole = false;
      break;
    }
    best->moved = true;
    // as likely another that lies like it: the cells between the two are in doubt
    best->lo = best->hi = best->d.at;
    for (const Entry &e : unsure_)
      if (!e.moved && alike(e.d, best->d)) best->lo = std::min(best->lo, e.d.at), best->hi = std::max(best->hi, e.d.at);
    size += drop ? 0 - size_t(best->d.len) : size_t(best->d.len);
    skips_ += drop ? 1 : -1;
  }
  if (size != n_cells) {
    move(drop, cells, n_cells);
    for (const Entry &e : unsure_)
      if (e.moved)
        for (size_t i = e.lo; i < e.hi && i < n_cells; i++) cells[i] |= kAllDoubts;
  }
  return whole;
}

// The symbols settle() marked, out of the frame's cells (drop) or back into them from spare_, in one pass over the
// cells: forwards when cells go, backwards when they come. Every symbol's `at` is where its cells are (or belong) after.
void SkipCount::move(bool drop, uint8_t *c, size_t &n) {
  if (drop) {
    size_t w = 0, r = 0;  // the cells before r are written up to w
    uint32_t gone = 0;
    for (Entry &e : unsure_) {
      const uint32_t at = e.d.at;
      e.d.at -= gone;
      if (!e.moved) continue;
      std::memmove(c + w, c + r, at - r);
      w += at - r, r = at + e.d.len, gone += e.d.len;
    }
    std::memmove(c + w, c + r, n - r);
    n -= gone;
  } else {
    uint32_t left = 0;  // cells still to come in before the place in hand
    for (const Entry &e : unsure_) left += e.moved ? e.d.len : 0;
    size_t r = n;  // the cells from r on are in their new places
    n += left;
    for (auto it = unsure_.rbegin(); it != unsure_.rend(); ++it) {
      Entry &e = *it;
      if (e.moved) {
        std::memmove(c + e.d.at + left, c + e.d.at, r - e.d.at);
        r = e.d.at, left -= e.d.len;
        std::memcpy(c + e.d.at + left, spare_.data() + e.spare, e.d.len);
      }
      e.d.at += left;
    }
  }
}

}  // namespace hdz
