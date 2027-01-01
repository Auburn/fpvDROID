// The frames in the front end's symbols (FrontEnd): where each begins, at its header or on schedule (start_frame), which
// headers are a frame's own (own_span), and the mode the frames go by, as the VTX's status packets name it
// (told_by_status) or its frames vote it in (mode_changed). What a symbol brings to the frame under way is
// frontend.cpp's (frame_symbol).
#include "frontend.h"

#include <algorithm>
#include <bit>
#include <iterator>

namespace hdz {

namespace {

// `gap` symbols as frames of mode m: how many they are (to the nearest), and the symbols over, one for each long
// frame among them
struct Frames {
  int64_t n, longs;
};
constexpr Frames frames_in(const Mode &m, uint64_t gap) {
  const uint64_t cyc = uint64_t(m.cycle());
  const int64_t n = int64_t((gap * uint64_t(m.long_every) + cyc / 2) / cyc);
  return {n, int64_t(gap) - n * m.frame};
}
// Whether `gap` symbols are whole frames of mode m apart: m.frame each and a symbol more for about every
// m.long_every-th (now and then fewer: the VTX's frames keep its camera's time, which no fixed cycle matches, so this
// does not go by FrontEnd::cycle_) ...
constexpr bool whole_frames(const Mode &m, uint64_t gap) {
  const auto [n, longs] = frames_in(m, gap);
  return n >= 1 && longs >= 0 && longs <= n / m.long_every + 1;
}
// ... of any mode a front end of the band takes
bool whole_frames(uint64_t gap, Band band) {
  return std::any_of(std::begin(kModes), std::end(kModes),
                     [gap, band](const Mode *m) { return m->band == band && whole_frames(*m, gap); });
}
// Whether a header `gap` symbols after a frame's start is late against whole frames of mode m, by no more than a
// header can be seen late: past the most long frames' symbols they can have, its 13 symbols ending before the mode's
// first picture symbol (its run of the header's kind goes on to there; a fade took its first symbols)
constexpr bool late_header(const Mode &m, uint64_t gap) {
  const auto [n, longs] = frames_in(m, gap);
  const int64_t late = longs - (n / m.long_every + 1);
  return n >= 1 && late > 0 && late <= m.picture_from - 16;
}
static_assert(late_header(k540p90crop, 285 + 39) && !late_header(k540p90crop, 285 + 40) &&
                  late_header(k1080p30, 853 + 18) && !late_header(k1080p30, 853 + 19) &&
                  late_header(k720p60, 427 + 1) && !late_header(k720p60, 427 + 2),
              "late past a long frame by up to 39 symbols in 540p90 crop, 18 in 1080p30, 1 in 720p60");
constexpr int FLY_MAX = 30;               // frames (0.5 s) started on schedule without their header being seen

}  // namespace

// Begins the frame whose header symbol s ends; or, no header seen, the one whose picture s begins (due), so that a fade,
// or an input too strong, that takes the header leaves the picture. (Not before: a header can come a symbol late.)
void FrontEnd::start_frame(uint64_t s, bool header_ends, bool exact) {
  std::optional<uint64_t> start;  // (a header's 13 symbols begin 3 after its frame)
  if (header_ends && s >= 15) start = start_at_header(s - 15, exact);
  const bool seen = start.has_value();
  const Mode &m = vtx_mode_.mode();
  if (const auto place = due(); !seen && place && s == *place + m.picture_from) start = place;
  if (!start) return;
  const uint64_t gap = have_start_ ? *start - frame_start_ : 0;  // (0: there was none since the lock)
  if (vtx_mode_.frame_begins(seen, gap)) {  // the VTX's mode is another now, and this frame the first laid out by it
    mode_changed();
  } else if (!have_start_ || gap >= 64 * uint64_t(m.cycle())) {
    cycle_ = any_cycle(m);
  } else {
    const int le = m.long_every;
    const auto [n, longs] = frames_in(m, gap);  // frames, long gaps passed
    unsigned next = 0;
    for (int c = 0; c < le; c++)
      if ((cycle_ >> c & 1) && (c + n) / le == longs) next |= 1u << (c + n) % le;
    // (none fits: the frames keep the camera's time, not the cycle. A long gap begins the cycle anew where it came, and
    // one that did not come when it was due still is)
    cycle_ = next ? next : longs > 0 ? 1u : 1u << (le - 1);
  }
  fly_ = seen ? 0 : fly_ + 1;
  frame_sched_ = !seen, frame_syms_ = frame_bad_ = frame_noise_ = 0;
  picture_.frame_begins(seen);
  if (in_frame_) dropped_++;
  in_frame_ = true, have_start_ = true;
  frame_start_ = *start;
  n_cells_ = 0;
  count_.frame_begins();
  row_out_ = strip_syms_ = strip_noise_ = 0;
}

// Where the next frame starts, if it is to begin on schedule should its header not show. The frames come m.frame symbols
// apart and about every m.long_every-th one more (m: the mode). cycle_ holds the places in that cycle the current frame
// can still have (a bit each; the long gap follows the last place): every frame's start strikes those that do not fit the
// symbols since the one before. With one place left the next frame is known; for FLY_MAX frames in a row at most, and
// only while the last frame read said the mode (VtxMode::agreed).
std::optional<uint64_t> FrontEnd::due() const {
  const Mode &m = vtx_mode_.mode();
  if (!std::has_single_bit(cycle_) || !vtx_mode_.agreed() || fly_ >= FLY_MAX) return {};
  return frame_start_ + m.frame + (cycle_ == 1u << (m.long_every - 1));
}

// Where the frame starts whose header has it start at `at`, if that header begins one.
// - One told by its sync symbol (exact: SymbolKinds::tell) begins one, whatever the frames before say. (MEASURED on 17
//   recordings, as recorded and with noise to 8 dB, 20 800 syncs: those off the frames' rhythm came after lost samples, or
//   were the VTX's own.)
// - One told by how its symbols lie can be noise's (a fade's end, samples that were zeros: kepyur MEASURED 125 such in 4 s
//   of a phone's recording, each a frame cut short and a frame of noise begun). Once the frames' rhythm is known (rhythm_)
//   one off it begins nothing, unless the one before it was off it too and this one is whole frames after that one: the
//   frames have moved. (Whole frames of any mode: a VTX set to another mode has its headers off the old one's.) And one late
//   against it (late_header), noise having taken its first symbols, begins nothing and is no sign that the frames moved:
//   missing samples bring them sooner (a lost bank by 5 symbols, and the window is moved), and no loss of whole banks that
//   leaves the window on the symbols (in the wide band 55, 110, ... banks) puts them late.
// - Either one, a symbol after a frame is due, is that frame's, which starts where it is due: a VTX sends a header a symbol
//   late now and then (427 symbols after the one before, the next 425, in 720p60; 1080p30: mode.h). A frame begun a symbol
//   early loses nothing, the symbol before its picture bringing no cells; one begun a symbol late can lose its picture's
//   first, and is static then. The second in a row says that the schedule is early, a long frame having come before its
//   place in the cycle: its frame starts at the header. (Left early, the schedule was two symbols early at the next such
//   long frame, no header was a frame's own any more, and after FLY_MAX frames they were passed over as late ones: in
//   960x720p60 ten frames in a row, every 1.4 s, that nothing counted.)
std::optional<uint64_t> FrontEnd::start_at_header(uint64_t at, bool exact) {
  if (!have_start_) return at;
  const Mode &m = vtx_mode_.mode();
  const uint64_t gap = at - frame_start_;
  if (!exact && gap < own_span()) return {};
  const auto place = due();
  const bool late = place && at == *place + 1, fits = exact || whole_frames(gap, band_);
  if (!late && (fits || !rhythm_ || gap >= 64 * uint64_t(m.cycle()))) {
    rhythm_ = fits, odd_.reset();
    return at;
  }
  if (!late && late_header(m, gap)) return {};
  if (odd_ && whole_frames(at - *odd_, band_)) {
    odd_.reset();
    return at;
  }
  odd_ = at;
  return late ? place : std::nullopt;
}

// The symbols after the last frame's start within which a header seen is that frame's own, and begins nothing: up to
// HEADER_SPAN (a fade can cut the run of the header's kind after the header short, and 13 more of it look like a header
// of their own). And all its picture, when the frame has said the VTX's mode by the run of the header's kind after its
// header (540p90 crop, 1080p30: VtxMode::frame_says_long_header; a frame begun at a header-like run inside a picture
// reads as 720p60): it is the VTX's frame, and a header in its picture is a header-like run (a fade's turned symbols).
// After a lock or a move, until two headers whole frames apart showed the frames' rhythm (rhythm_), such a run began a
// frame of its own, 60 to 200 symbols into the true one, which went. The span ends where the next frame's header can
// come at the soonest, should this one's have been seen late (late_header): the frame's word proves its header, not
// its place to the symbol (a 540p90 crop frame reads as such begun up to 7 symbols late, a 1080p30 one up to 11), so
// the frames' rhythm still waits for the next header. (Taken as the rhythm, a frame begun two symbols early after a
// move had the next nine headers passed over as late.) MEASURED on the phone's seventeen recordings that decode
// (antenna A, whole) on main 29a84cd, as recorded, with a lost bank every 0.7 s and with noise to 14, 11 and 8 dB:
// true frames given up for a later header 4 -> 0, 4 -> 0, 4 -> 1, 3 -> 1, 10 -> 4; frames given 1, 1, 2, 0 and 1 more,
// whole frames the same; 2 to 7 fewer dropped.
uint64_t FrontEnd::own_span() const {
  const Mode &m = vtx_mode_.mode();
  return vtx_mode_.frame_says_long_header() ? uint64_t(m.frame - (m.picture_from - 16)) : uint64_t(HEADER_SPAN);
}

// The VTX's status packets name its mode (told_mode): the frames go by it from the first two in a row on, and a frame
// under way laid out by another mode goes. True when they changed the mode. (Looked at once a packet.)
bool FrontEnd::told_by_status() {
  const Osd &o = dl_.osd();
  if (o.packets == told_packets_) return false;
  told_packets_ = o.packets;
  const Mode *t = told_mode(o, band_);
  if (!t || !vtx_mode_.told(*t)) return false;
  if (in_frame_) in_frame_ = false, dropped_++;
  mode_changed();
  return true;
}

// The frames go by vtx_mode_'s mode from now on (its frames voted it in, or the VTX's status said it): where in its
// cycle of long frames the next one is, is not known, and where its pictures begin is its own.
void FrontEnd::mode_changed() {
  count_.mode(), spoiled_.reset();
  const Mode &m = vtx_mode_.mode();
  cycle_ = any_cycle(m), shown_mode_ = &m;
  picture_.mode(m);
}

}  // namespace hdz
