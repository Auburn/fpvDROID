// fpvDROID decoder: where NTSC's colour subcarrier is, by the bursts of a signal of any strength (burst_lock.h gives it
// each line's, and has the line's colour drawn by what comes of it).
//
// One line's burst is mostly noise on a weak signal: an FM signal's noise grows with the frequency, and the burst
// sits at the top of the band. A reference that follows single bursts swings with it, and the picture gets bands of
// green and purple. But what a burst's phase is made of can be told apart, by how each part goes on from line to
// line:
//  - the subcarrier itself runs on evenly, by its drift: the camera's crystal against the adapter's. MEASURED on the
//    recordings: 50 to 128 Hz off (0.02 to 0.05 rad a line), and that changes by less than 0.1 Hz in a second;
//  - its sway comes and goes: in a fade reflections turn the burst by 1 to 3 rad for some tens of lines, and the
//    picture's colour by less;
//  - the noise is another on every line, and how much of it there is is measured over the bursts (Burst::noise).
// A Kalman filter keeps the first two apart, with how sure it is of either, and takes a burst for as much as the
// noise leaves it worth. So the same reference does for a clean signal and for one at the noise, there is nothing to
// switch between, and a fade leaves it where it was. MEASURED on ten clips of a scene behind recorded weak links,
// against the scene: pictures with a band in a wrong hue 14 and 20 in a hundred before, 3 and 12 since; on the links'
// own recordings blocks turned by more than 30 degrees 6 to 17 in a hundred at 6 to 14 dB, under 1.5 since.
//
// It is unsure of nothing but small errors, though: a subcarrier that is suddenly elsewhere (another camera, samples
// lost untold) it takes for noise, line after line. Three things put that right:
//  - the decoder says when the signal has jumped (moved());
//  - a clean signal's bursts that all lie off the reference at one angle for kOffLines lines are followed at once;
//  - for the rest the last 1024 lines are searched for a phase and drift that explain them better by far (search()).
#pragma once
#include <complex>
#include <cstdint>

namespace kp {

class ColourReference {
public:
  // The burst of line `line`: its mean against the decoder's free-running oscillator (MHz), and the colour path's noise
  // over it (a sample: mean square). depth: the sync depth, which a burst's size is judged by.
  void take(std::complex<float> burst, float noise, int64_t line, float depth);
  // The signal has jumped: its subcarrier may be anywhere now, and may run on otherwise than it did, if it is another
  // camera's. (Kept as sure of the drift as it was, the filter took one 75 Hz off for sway, and the whole picture's
  // hue was 20 degrees wrong at first, and right only after a second.)
  void moved();

  // What the picture's colour is drawn against: the phase on the line taken last (rad), the bursts' size, larger the
  // less sure it is that there is any colour (so what is drawn against it is paler), and whether it is to be drawn at
  // all.
  double phase() const { return _phase + kDrawnSway * _sway; }
  float size() const { return _drawn; }
  bool on() const { return _on; }

private:
  using cf = std::complex<float>;
  // The filter, a line's worth: how far the subcarrier's phase and its drift walk by themselves (rad squared), how
  // large the sway is (rad rms) and for how many lines it lasts, and how unsure the first burst leaves phase and
  // drift. (A drift held a hundred times stiffer slipped on a subcarrier drifting by 15 Hz a second, and no picture
  // was better for it. Without the sway it is a little worse: on one recorded link .936 of the bursts' power in line
  // with it, not .943.)
  static constexpr double kPhaseWalk = 1e-5, kDriftWalk = 1e-11, kSway = 0.25, kSwayLines = 60;
  static constexpr double kPhaseAtFirst = 1, kDriftAtFirst = 0.05 * 0.05;
  static constexpr double kDrawnSway = 0.8;  // of the sway, what the picture's colour is turned by
  // The most drift, rad a line: 750 Hz, some tens of ppm for either crystal and more
  static constexpr double kReach = 0.3;
  // The noise in a burst's mean, each way, of the colour path's noise a sample: MEASURED on generated signals, 0.18 to
  // 0.20 of it. The colour path's is that of the last 64 lines or so: a line's own says little, and counted by that the
  // bursts did no better.
  static constexpr float kNoise = 0.195f;
  static constexpr float kLate = 1.f / 64;   // how fast that noise, and the bursts' size, follow a line
  static constexpr float kLeastNoise = 1e-5f;  // MHz squared, for bursts measured without any

  // A clean signal's bursts this many lines running further than kOffBy rad off the reference: it has jumped. Clean:
  // their power this many times the noise in them. (Reflections turn a strong signal's bursts too, by 20 to 90
  // degrees. MEASURED on three flights: no jump taken for one that was none; with a smaller angle 8.)
  static constexpr int kOffLines = 48;
  static constexpr float kOffBy = 1.2f, kOffClean = 12;

  // The search: the bursts of the last kBlocks blocks of kBlock lines, looked through every kSearchEvery blocks for a
  // phase and drift that explain them better than the reference does, by kBetter (the logarithm of how much likelier:
  // 16 is nine million times), and lie kOffLeast rad and more from it (nearer by, the filter is as good, and after a
  // jump too new to be most of the blocks the search finds a slope between the two: 138 lines to follow one where it
  // is 47).
  static constexpr int kBlock = 8, kBlocks = 128, kSearchEvery = 32;
  static constexpr float kBetter = 16, kOffLeast = 0.5f;

  // Colour or none. A burst is about a quarter of the sync's depth: one of kFaint of that kSmall of the depth is none
  // (a camera without colour), from kPlain of it on it is one. Until a burst has stood kStandsOut times what noise
  // makes of its size over the noise for kCameraLines lines the camera may have none at all, and small ones are taken
  // for the noise they may be; one that is plainly missing for kMissingLines lines puts it back to that.
  static constexpr float kSmall = 0.08f, kFaint = 0.1f, kPlain = 0.3f, kStandsOut = 5, kMaybeNoise = 4;
  static constexpr int kCameraLines = 128, kMissingLines = 512;
  // A sample's noise counts as so much of the burst's power, when it pales the colour
  static constexpr float kPaler = 0.003f;
  static constexpr float kLeastSure = 0.02f;  // less sure than this: no colour
  static constexpr int kFirst = 32;           // ... nor in the first lines

  void predict(double lines);
  bool jumped(cf at);
  void keep(cf burst);
  void correct(cf at);
  void search();
  void judge(float depth);
  void open(double phase, double drift, double both = 0);
  float in_a_burst() const { return kNoise * _noise + kLeastNoise; }  // the noise in a burst's mean, each way

  double _phase = 0, _drift = 0, _sway = 0;  // rad, rad a line, rad
  double _p[3][3] = {};  // how unsure of each, and of each two together (the upper half: _p[i][j], i <= j)
  float _size = 0;       // the bursts' size as far as they agree with the reference, MHz
  float _noise = 0;      // the colour path's noise lately, a sample (mean square)
  int64_t _last = -1;    // the line taken last (-1: none yet)
  int _lines = 0;        // lines taken (up to kMany: it is only asked whether it is one of the first)
  cf _off{};             // a clean signal's bursts while they lie off the reference: the sum of their directions ...
  int _off_n = 0;        // ... and how many
  // The search's blocks, a ring: each one's bursts added up, turned back by the reference as it was at the block's
  // first line and would have run on from there; by how many bursts, and by their worth (1 / in_a_burst())
  struct Block {
    cf sum{};
    float worth = 0;
    double phase = 0, drift = 0;
    int64_t line = 0;
  };
  Block _blocks[kBlocks];
  int _head = 0, _filled = 0, _in = 0;  // the block in hand, how many there are, and the lines in the one in hand
  int _seen = 0, _missing = 0;  // lines running with a burst that stands out; lines without the one there was
  bool _camera = false;         // the camera sends colour
  float _whole = 0;             // how large its burst is, MHz
  float _drawn = 0;
  bool _on = false;
  static constexpr int kMany = 1000;
};

}  // namespace kp
