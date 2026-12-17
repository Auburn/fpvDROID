// How many of a frame's symbols bring no cells, and the doubtful symbol that count puts right (from
// apoorv1in/fpvDROID, GPL-2.0).
//
// Inside a frame's picture some symbols are of the header's kind and bring no cells (symbol_kind.h): the front end
// passes them over. One symbol judged the wrong way, a picture symbol passed over or one without cells taken, puts
// every cell after it a symbol off, and the picture is coloured noise from there down. Most frames of a mode pass over
// as many symbols as the frames before, so the count most of the last SEEN frames had says which way a symbol was
// misjudged, and before the frame is whole it is put right (settle): a taken one out, or one passed over back in (its
// cells kept aside for that).
//
// The count alone is no reason to move a symbol: the symbol must be doubtful (SymbolKinds::doubtful: taken though it
// lies little like a picture symbol, passed over though it lies little like one without cells) and look like the
// other kind as well (movable). Where it cannot be told which symbol to move, the frame's cells are in place only up
// to the first that may move, and the frame is given up to there (settle: false).
//
// A lost symbol (placeholders: FrontEnd::mark_lost) says nothing of its kind. Its cells are taken, so that the cells
// after it keep their places, and it may go either way.
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace hdz {

class SkipCount {
 public:
  // What was done with a doubtful symbol's cells: taken into the frame's, passed over, or taken of a lost symbol
  enum class Took : uint8_t { Cells, None, Lost };
  struct Doubtful {
    int k;             // the frame's symbol
    Took took;
    float how;         // how much it looks like a symbol without cells (SymbolKinds::Shares::axes: a picture symbol
                       // -0.6, one without cells +1); a lost one: 0.5, as likely either
    float loud;        // its power against the symbols around it (SymbolKinds::loudness; < 0: not known)
    uint32_t at, len;  // its cells: where in the frame's they are (or, passed over, belong), and how many
  };

  SkipCount() { unsure_.reserve(UNSURE); }
  // The frames go by another mode from now on: what its frames' count was goes.
  void mode() { expect_ = -1, past_n_ = 0; }
  // A frame begins: none of its symbols has come.
  void frame_begins() { unsure_.clear(), spare_.clear(), skips_ = 0, settled_ = false, hold_ = NONE; }
  // A count is known, so a frame can be settled: until then a lost symbol ends its frame (FrontEnd::lost_cells).
  bool known() const { return expect_ >= 0; }

  // Each symbol of the frame's picture, in order (from the mode's picture_from to the frame's last): one whose kind is
  // sure, by whether its cells were taken; or a doubtful one, with its cells as take_cells wrote them (those of one
  // passed over are kept, should settle() take it back).
  void sure(bool taken) { skips_ += !taken; }
  void doubtful(const Doubtful &d, const uint8_t *cells);
  // Of the frame's n_cells so far, those settle() will neither move nor doubt: the cells before the first symbol it
  // may move, or that lies like one (strips are given that far: FrontEnd::frame_symbol).
  size_t firm(size_t n_cells) const { return settled_ || !known() || hold_ > n_cells ? n_cells : hold_; }

  // The frame's last symbol is in (once a frame): its count is put right in `cells` (n_cells of them, room for `room`).
  // rhythm: the frame began on the frames' rhythm (FrontEnd::rhythm_). False: the cells are in place only up to
  // n_cells, which is cut to that (0: none of them is).
  bool settle(uint8_t *cells, size_t &n_cells, size_t room, bool rhythm);
  bool settled() const { return settled_; }

 private:
  struct Entry {
    Doubtful d;
    uint32_t spare;   // (passed over) where in spare_ its cells are
    bool moved;       // settle(): taken out, or taken back ...
    uint32_t lo, hi;  // ... and the cells then in doubt, lo <= i < hi
  };
  static bool taken(const Doubtful &d) { return d.took != Took::None; }
  static bool movable(const Doubtful &d);
  // As likely the one settle() should move as `a` is: of the same side, lying like it.
  static bool alike(const Doubtful &a, const Doubtful &b);
  void move(bool drop, uint8_t *cells, size_t &n_cells);

  static constexpr int SEEN = 8;
  static constexpr size_t UNSURE = 64;  // doubtful symbols of a frame kept (the rest stay as they were judged)
  static constexpr size_t NONE = ~size_t(0);
  int past_[SEEN] = {}, past_n_ = 0;  // the last SEEN frames' counts as they were judged
  int expect_ = -1;                   // the count most of them had (< 0: none yet)
  int skips_ = 0;                     // the frame's symbols passed over so far
  bool settled_ = false;
  std::vector<Entry> unsure_;         // its doubtful symbols, in order
  std::vector<uint8_t> spare_;        // the cells of those passed over
  size_t hold_ = NONE;                // firm(): where the first of them that settle() may move, or doubt, has its cells
};

}  // namespace hdz
