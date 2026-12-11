// kp_hdz_rules_tests: the rules the HDZero front end goes by, each by itself on numbers, no samples (ctest:
// "hdz_rules"): the VTX's own word on its mode in its status packet, the mode a frame's symbols say and the vote on it,
// where a mode's pictures are taken from (dsp/hdz/mode.h), and how a symbol's kind is told and whether it brings
// picture cells (dsp/hdz/symbol_kind.h). The decoder as a whole on the synthetic transmitter is kp_hdz_tests'
// (hdz_tests.cpp).
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "hdz_tx.h"
#include "mode.h"
#include "symbol_kind.h"

using namespace kp;

static int g_checks = 0, g_failed = 0;
#define CHECK(c)                                                                  \
  do {                                                                            \
    g_checks++;                                                                   \
    if (!(c)) {                                                                   \
      g_failed++;                                                                 \
      std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c);  \
    }                                                                             \
  } while (0)

// The VTX's own word on its mode, the first byte of its status packet (mode.h, kStatusModes: the goggles' bytes), and
// what the front end goes by: a status packet that names a mode the decoder does not take keeps the frames back
// (undecoded_mode; nothing else does: no packet yet, a mode the decoder takes, a byte the goggles do not know), and two
// in a row that name one of the decoder's modes of the front end's band tell it (told_mode).
static void the_vtx_says_its_mode() {
  // the bytes of the modes the decoder takes say them by the decoder's own names (which is how they count as taken),
  // and the goggles know six more
  const auto says = [](uint8_t code, const char *name) {
    const hdz::StatusMode *m = hdz::status_mode(code);
    return m && m->code == code && std::strcmp(m->name, name) == 0;
  };
  CHECK(says(0xAA, hdz::k720p60.name) && says(0x99, hdz::k720p60.name));
  CHECK(says(0x44, hdz::k540p90crop.name) && says(0x77, hdz::k1080p30.name));
  CHECK(says(0x66, "720p50") && says(0xCC, "720p30") && says(0xEE, "540p90") && says(0x55, "960x720p60") &&
        says(0x33, "540p60") && says(0xBB, "1080p24"));
  int known = 0;
  for (int c = 0; c < 256; c++) known += hdz::status_mode(uint8_t(c)) != nullptr;
  CHECK(known == 10);  // and no other byte
  for (const hdz::Mode *m : hdz::kModes) CHECK(hdz::decoder_takes(m->name));
  CHECK(!hdz::decoder_takes("720p50") && !hdz::decoder_takes("1080p24"));

  hdz::Osd link;  // the data link as the front end holds it: no status packet yet
  link.status[0] = 0xBB;
  CHECK(hdz::undecoded_mode(link) == nullptr);
  link.have_status = true;  // a 1080p24 VTX's
  const hdz::StatusMode *u = hdz::undecoded_mode(link);
  CHECK(u && u->code == 0xBB && std::strcmp(u->name, "1080p24") == 0);
  for (uint8_t c : {0xAA, 0x99, 0x44, 0x77, 0xEE, 0x55, 0x33, 0x00, 0x12, 0xFF}) {  // decoded, or not a mode the goggles know
    link.status[0] = c;
    CHECK(hdz::undecoded_mode(link) == nullptr);
  }
  for (uint8_t c : {0x66, 0xCC, 0xBB}) {
    link.status[0] = c;
    CHECK(hdz::undecoded_mode(link) == hdz::status_mode(c));
  }
  // told: two packets in a row, the mode of the front end's band (the narrow band's 540p60 to a narrow front end alone)
  link.status_repeats = 1, link.status[0] = 0x55;
  CHECK(hdz::told_mode(link, hdz::Band::Wide) == nullptr);
  link.status_repeats = 2;
  CHECK(hdz::told_mode(link, hdz::Band::Wide) == &hdz::k960x720p60 && hdz::told_mode(link, hdz::Band::Narrow) == nullptr);
  link.status[0] = 0xAA;
  CHECK(hdz::told_mode(link, hdz::Band::Wide) == &hdz::k720p60);
  link.status[0] = 0x33;
  CHECK(hdz::told_mode(link, hdz::Band::Wide) == nullptr && hdz::told_mode(link, hdz::Band::Narrow) == &hdz::k540p60);
  link.status[0] = 0x66;
  CHECK(hdz::told_mode(link, hdz::Band::Wide) == nullptr);  // (not decoded: undecoded_mode's)
  for (const hdz::Mode *m : hdz::kModes) {  // the transmitter's bytes, as the VTX's firmware sends them
    link.status[0] = uint8_t(hdztx::vtx_byte(*m));
    CHECK(hdz::told_mode(link, m->band) == m);
  }

  // the shape the goggles show the picture at: the mode's own, or in 720p60 and 960x720p60 the camera's, which the
  // status packet's byte 11 gives (none before a packet, or of a byte they do not know)
  const auto shape = [](const hdz::Mode &m, const hdz::Osd &l) {
    const char *a = hdz::picture_aspect(m, l);
    return std::string(a ? a : "none");
  };
  const hdz::Osd fresh;
  CHECK(shape(hdz::k720p60, fresh) == "none" && shape(hdz::k960x720p60, fresh) == "none");
  CHECK(shape(hdz::k1080p30, fresh) == "16:9");
  for (const hdz::Mode *m : {&hdz::k540p90crop, &hdz::k540p90, &hdz::k540p60}) CHECK(shape(*m, fresh) == "4:3");
  link.status[11] = 0x55;  // a 16:9 camera
  CHECK(shape(hdz::k720p60, link) == "16:9" && shape(hdz::k960x720p60, link) == "16:9");
  CHECK(shape(hdz::k540p90crop, link) == "4:3" && shape(hdz::k540p90, link) == "4:3");  // (the goggles' own)
  link.status[11] = 0xAA;  // a 4:3 one
  CHECK(shape(hdz::k720p60, link) == "4:3" && shape(hdz::k960x720p60, link) == "4:3");
  CHECK(shape(hdz::k1080p30, link) == "16:9");
  link.status[11] = 0x00;
  CHECK(shape(hdz::k720p60, link) == "none" && shape(hdz::k1080p30, link) == "16:9");
}

// How the VTX's mode is settled from what its frames say (mode.h ModeVote): 720p60 for a start, another mode from a
// fresh one's first frames at once, from a settled one only by MODE_CHANGE more frames for it than against, so a
// burst of misread frames moves nothing; each other mode counted apart.
static void the_modes_vote() {
  const hdz::Mode &a = hdz::k720p60, &b = hdz::k540p90crop, &c = hdz::k1080p30;
  const auto tell = [](hdz::ModeVote &v, const hdz::Mode &m, int times) {  // how often that changed the mode
    int changes = 0;
    for (int i = 0; i < times; i++) changes += v.told(m);
    return changes;
  };
  hdz::ModeVote v;
  CHECK(&v.mode() == &a);
  CHECK(tell(v, b, hdz::MODE_FIRST - 1) == 0 && &v.mode() == &a);
  CHECK(v.told(b) && &v.mode() == &b);
  // settled: ten headers misread leave it, and count for nothing once as many right ones have followed
  CHECK(tell(v, a, 10) == 0 && tell(v, b, 10) == 0);
  CHECK(tell(v, a, hdz::MODE_CHANGE - 1) == 0 && &v.mode() == &b);
  CHECK(tell(v, c, hdz::MODE_CHANGE - 1) == 0 && &v.mode() == &b);  // (two others, each short of a change)
  CHECK(v.told(a) && &v.mode() == &a);  // the VTX was set to another mode
  // a fresh one whose first headers say 720p60 is settled on it: as many of another mode no longer move it ...
  hdz::ModeVote agreed;
  CHECK(tell(agreed, a, hdz::MODE_FIRST) == 0 && tell(agreed, b, hdz::MODE_FIRST) == 0 && &agreed.mode() == &a);
  // ... unless the lock broke among them: those were not headers in a row
  hdz::ModeVote broken;
  tell(broken, a, hdz::MODE_FIRST - 1), broken.stream_broken(), tell(broken, a, 1);
  CHECK(tell(broken, b, hdz::MODE_FIRST) == 1 && &broken.mode() == &b);
}

// What a frame says of the mode is a vote only where its frame ends (mode.h VtxMode): when the next header comes a
// frame of that mode after its own. Frames begun at false headers in 540p90 crop's long run read as 1080p30, and their
// next header comes a 540p90 crop frame later: they settle nothing.
static void a_reading_votes_where_its_frame_ends() {
  const hdz::Mode &p60 = hdz::k720p60, &crop = hdz::k540p90crop, &p30 = hdz::k1080p30;
  // the first symbols of a frame of mode `of` (its frame 0: these three's headers are one length in every frame), as
  // the front end classes them, read by v: does it say v's mode?
  const auto read = [](hdz::VtxMode &v, const hdz::Mode &of) {
    bool agrees = true;
    for (int s = 0; s <= hdz::ModeReader::LONG_TO; s++) agrees &= v.symbol(s, s >= hdztx::header_end(of, 0));
    return agrees;
  };
  // n frames of mode `of`, the next frame begun `gap` symbols after each: how often that changed v's mode
  const auto frames = [&](hdz::VtxMode &v, const hdz::Mode &of, int n, int gap, bool header_seen = true) {
    int changes = 0;
    for (int i = 0; i < n; i++) read(v, of), changes += v.frame_begins(header_seen, uint64_t(gap));
    return changes;
  };
  hdz::VtxMode v;
  CHECK(&v.mode() == &p60 && !v.agreed());
  CHECK(read(v, p60) && v.agreed());  // a frame of the mode it has
  v.frame_begins(true, uint64_t(p60.frame));
  CHECK(!read(v, crop) && !v.agreed());  // one of another: no picture of this mode
  v.frame_begins(true, 0);
  // read as 1080p30, the next header where a 540p90 crop frame ends: no votes, however many
  CHECK(frames(v, p30, 2 * hdz::MODE_FIRST, crop.frame) == 0 && &v.mode() == &p60);
  // nor when the next frame was begun on schedule, its header not seen
  CHECK(frames(v, p30, 2 * hdz::MODE_FIRST, p30.frame, false) == 0 && &v.mode() == &p60);
  // the next header where a 1080p30 frame ends, a long one too: the first MODE_FIRST of them settle the mode
  CHECK(frames(v, p30, hdz::MODE_FIRST - 1, p30.frame) == 0 && &v.mode() == &p60);
  CHECK(frames(v, p30, 1, p30.frame + 1) == 1 && &v.mode() == &p30);
  CHECK(read(v, p30) && v.agreed());
  // what a frame said waits for the next header only while the frames come one after the other
  v.stream_broken();
  CHECK(!v.agreed() && !v.frame_begins(true, uint64_t(p30.frame)));
}

// Where a mode's pictures are taken from (mode.h PictureStart), and when a frame's has begun: at three picture symbols
// in a row. A measured mode's are taken from its picture_from, wherever its frames' pictures begin. One not measured
// (960x720p60) from its picture_from until ENOUGH frames have taught where theirs begin, then from the earliest symbol
// a SHARE-th of them began at: the earlier of two starts however few frames have it (540p90's 38 in 4 frames of 11,
// 540p60's in 2 of 59: the median of the last 15, which this replaces, took the later and cut those frames), and not a
// start one frame alone had. What it has learned stays for as long as the mode does: frames that do not teach (begun
// on schedule, or in a signal that is not clean) change nothing, however many and wherever they begin; an earlier
// start that shows later is taken at once, a later one only when the start it has is down to half a share; and it
// goes with the mode.
static void where_pictures_are_taken_from() {
  using PS = hdz::PictureStart;
  // n frames of mode m whose pictures begin at symbol `at` (the symbols before it of the header's kind), as the front
  // end gives them: from the mode's picture_from on
  const auto frames = [](PS &p, const hdz::Mode &m, int n, int at, bool teaches = true) {
    for (int f = 0; f < n; f++) {
      p.frame_begins();
      for (int s = m.picture_from; s < at + 3; s++) p.symbol(s, s >= at, teaches);
    }
  };
  const hdz::Mode &p90 = hdz::k540p90, &wide = hdz::k960x720p60;
  CHECK(p90.measured && p90.picture_from == 38 && !wide.measured);
  PS p(p90);
  for (int cycle = 0; cycle < 40; cycle++) frames(p, p90, 4, 38), frames(p, p90, 7, 39);  // its cycle of 11
  CHECK(p.from() == 38);
  // begun: at the third picture symbol in a row, not at two and one after a symbol of the header's kind
  p.frame_begins();
  for (const int s : {38, 39}) p.symbol(s, true, true);
  p.symbol(40, false, true), p.symbol(41, true, true), p.symbol(42, true, true);
  CHECK(!p.begun());
  p.symbol(43, true, true);
  CHECK(p.begun());
  p.frame_begins();
  CHECK(!p.begun());

  // not measured: learned, once enough frames have taught
  const int from = wide.picture_from, enough = int(PS::ENOUGH);
  p.mode(wide);
  CHECK(p.from() == from);
  frames(p, wide, 1, from);  // (one frame begun at the mode's picture_from itself, by noise: that is no start either)
  frames(p, wide, enough - 2, 58);
  CHECK(p.from() == from);
  frames(p, wide, 1, 58);
  CHECK(p.from() == 58);
  // frames that do not teach change nothing, and one frame begun early (noise) is no start
  frames(p, wide, 2000, 30, false);
  frames(p, wide, 1, 40);
  CHECK(p.from() == 58);
  // an earlier start is taken at once when two frames have it; the later is gone back to only when the earlier one's
  // frames are down to half a share (here two frames of 6 x SHARE)
  frames(p, wide, 1, 56);
  CHECK(p.from() == 58);
  frames(p, wide, 1, 56);
  CHECK(p.from() == 56);
  frames(p, wide, 6 * int(PS::SHARE) - enough - 5, 58);
  CHECK(p.from() == 56);
  frames(p, wide, 5, 58);
  CHECK(p.from() == 58);
  // two starts by turns: the earlier, from the first moment (the median took the later: 540p90's static frames)
  p.mode(wide);
  CHECK(p.from() == from);
  for (int cycle = 0; cycle < 24; cycle++) frames(p, wide, 4, 57), frames(p, wide, 7, 58);  // 264 frames
  CHECK(p.from() == 57);
  // ... and when few frames have it (2 in 59), through the counts' halving (FULL frames) and long after
  p.mode(wide);
  for (int i = 0; i < 5; i++) frames(p, wide, 2, 57), frames(p, wide, 57, 58);  // 295 frames
  CHECK(p.from() == 57);
  for (int i = 0; i < 3 * int(PS::FULL) / 59; i++) frames(p, wide, 2, 57), frames(p, wide, 57, 58);
  CHECK(p.from() == 57);
  // a start past the symbols counted is taken as the last of them
  p.mode(wide);
  frames(p, wide, enough, from + PS::SPAN + 6);
  CHECK(p.from() == from + PS::SPAN - 1);
}

// How a symbol's kind is told (symbol_kind.h). The line between picture symbols and the header's kind follows the
// noise, by the median of the last symbols' shares of cells on the inner points: at 8 dB the header's kind have 0.141
// there, over the fixed line of 0.1, and 540p90 crop's header is 52 of them in a row, which must not become the
// median. And a symbol under the noise's line is a picture symbol all the same (a fade's) unless it is louder than the
// symbols around it, as the header's kind are.
static void the_kinds_of_symbol() {
  constexpr int kLook = 15;  // (the front end's, with its channel window of 8 pilot cycles)
  hdz::SymbolKinds k(kLook);
  uint64_t s = 0;
  const auto pictures = [&](int n, float share) {  // n symbols with that share: how many are picture symbols
    int got = 0;
    for (int i = 0; i < n; i++) got += k.picture(s++, share);
    return got;
  };
  CHECK(pictures(200, 0.258f) == 200 && pictures(52, 0.003f) == 0 && pictures(200, 0.258f) == 200);  // clean
  CHECK(pictures(hdz::SymbolKinds::WIN, 0.327f) == hdz::SymbolKinds::WIN);                          // 8 dB
  CHECK(pictures(52, 0.141f) == 0 && pictures(200, 0.327f) == 200 && pictures(1, 0.141f) == 0);
  CHECK(hdz::SymbolKinds::noise_alone(0.43f) && !hdz::SymbolKinds::noise_alone(0.37f));
  // symbols as they come, each asked about kLook later (as the front end equalizes them): all as loud as each other
  // but the 50th
  bool first = true, quiet = false, under_fixed = true, loud = true;
  for (uint64_t sym = 0; sym <= 60 + kLook; sym++) {
    k.came(sym, sym == 50 ? 1.2f : 1.0f);
    if (sym == 1 + kLook) first = k.faded_picture(1, 0.15f);  // (not known: nothing came two before it)
    if (sym == 40 + kLook) quiet = k.faded_picture(40, 0.15f), under_fixed = k.faded_picture(40, 0.05f);
    if (sym == 50 + kLook) loud = k.faded_picture(50, 0.15f);
  }
  CHECK(quiet && !under_fixed && !loud && !first);
  CHECK(k.faded_picture(60, 0.15f));
  k.reset();  // a new run of symbols: none of those came in it
  CHECK(!k.faded_picture(60, 0.15f));
}

// Whether a symbol inside a frame brings picture cells (symbol_kind.h picture_cells): first by how its cells lie
// (`axes`: 16QAM -1, about -0.6 with noise; the header's kind's points on the axes +1), where the share's line and
// the loudness do not speak against it; else as before (the line, and faded_picture where inside the picture).
static void a_symbols_cells_by_how_they_lie() {
  constexpr int kLook = 15;
  hdz::SymbolKinds k(kLook);
  for (uint64_t s = 0; s < 200; s++) k.picture(s, 0.258f);  // clean: the line at 0.129
  CHECK(std::fabs(k.line() - 0.129f) < 1e-4f);
  // symbols as they come, each asked about kLook later (as the front end equalizes them): as loud as each other but 50
  // (1.3 x: the header's kind's) and 60 (1.12 x)
  uint64_t came = 0;
  const auto until = [&](uint64_t s) {  // the symbols to s + kLook have come
    for (; came <= s + kLook; came++) k.came(came, came == 50 ? 1.3f : came == 60 ? 1.12f : 1.0f);
  };
  // a symbol inside the picture, its share by its own power the same as by the running scale (as it is outside a
  // fast fade)
  const auto cells = [&](uint64_t s, float share, float axes) {
    return k.picture_cells(s, {.inner = share, .own = share, .axes = axes}, true);
  };
  until(40);
  CHECK(std::fabs(k.loudness(40) - 1.0f) < 1e-4f);
  // 16QAM's cells are picture cells, whatever the share (a fade's picture symbol, its share under the line)
  CHECK(cells(40, 0.258f, -0.5f) && cells(40, 0.05f, -0.5f));
  // points on the axes: the header's kind, its share pushed over the line by noise or a lagging scale ...
  CHECK(!cells(40, 0.003f, 0.95f) && !cells(40, 0.15f, 0.9f));
  // ... unless the share is well over the line and the symbol not loud: a 16QAM symbol a fade turned by 45 degrees,
  // which reads as the header's kind. Its share by its own power says the same; a fast fade's start, where the running
  // scale is too big and every symbol's points shrink into the inner square (the share 1 or near it), does not move
  // that one
  CHECK(cells(40, 0.20f, 0.5f) && k.picture_cells(40, {.inner = 0.20f, .own = 0.26f, .axes = 0.5f}, true));
  CHECK(!k.picture_cells(40, {.inner = 0.28f, .own = 0.01f, .axes = 0.73f}, true));
  CHECK(!k.picture_cells(40, {.inner = 0.99f, .own = 0.0f, .axes = 0.96f}, true));
  // not sure how they lie (a fade's dip, near 0): as before
  CHECK(cells(40, 0.20f, 0.2f) && !cells(40, 0.05f, 0.2f));  // (under the fixed line: not a picture symbol)
  CHECK(cells(40, 0.11f, 0.2f));  // faded_picture: inside the picture only
  CHECK(!k.picture_cells(40, {.inner = 0.11f, .own = 0.11f, .axes = 0.2f}, false));
  until(50);
  CHECK(std::fabs(k.loudness(50) - 1.3f) < 1e-4f);
  CHECK(cells(50, 0.05f, -0.5f));  // 16QAM, however loud (a picture symbol whose neighbours have faded)
  // loud, not sure how they lie and the share not far over the line: the header's kind; far over it, as before
  CHECK(!cells(50, 0.20f, 0.2f) && cells(50, 0.26f, 0.2f) && !cells(50, 0.11f, 0.2f));
  until(60);  // 1.12 x: loud enough to make points on the axes the header's kind, not to make unsure ones so
  CHECK(!cells(60, 0.20f, 0.5f) && cells(60, 0.20f, 0.2f));
  // loudness not known (the symbols two before did not come in this run): the cells and the line decide
  k.reset();
  CHECK(k.loudness(60) < 0 && cells(60, 0.20f, 0.2f) && !cells(60, 0.15f, 0.9f) && cells(60, 0.20f, -0.4f));
}

int main() {
  the_vtx_says_its_mode();
  the_modes_vote();
  a_reading_votes_where_its_frame_ends();
  where_pictures_are_taken_from();
  the_kinds_of_symbol();
  a_symbols_cells_by_how_they_lie();
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
