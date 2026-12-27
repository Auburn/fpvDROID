// kp_elrs: the ELRS finder (dsp/elrs.h) over a recording made at 2.4 GHz (kp_live --watch 2440 --record S PREFIX, or
// one of the app's IQ captures): the link it finds in each stretch, and with -v the bursts it saw.
//
//   kp_elrs PREFIX.pk48 [--start S] [--seconds S] [--every S] [--chunk-ms MS] [-v]
//   --every S: what the bursts of the last 2 s say, every S seconds of the recording (default 0.5)
//   --chunk-ms: the samples handed to the finder a call (default 10), as the radio would hand them on
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "elrs.h"
#include "iq_file.h"
#include "recording_meta.h"

using namespace kp;

int main(int argc, char **argv) {
  std::string path;
  double start = 0, seconds = 3, every = 0.5, chunk_ms = 10;
  bool verbose = false;
  for (int i = 1; i < argc; i++) {
    const std::string k = argv[i];
    if (k == "--start" && i + 1 < argc) start = std::atof(argv[++i]);
    else if (k == "--seconds" && i + 1 < argc) seconds = std::atof(argv[++i]);
    else if (k == "--every" && i + 1 < argc) every = std::atof(argv[++i]);
    else if (k == "--chunk-ms" && i + 1 < argc) chunk_ms = std::atof(argv[++i]);
    else if (k == "-v") verbose = true;
    else if (path.empty() && k[0] != '-') path = k;
    else {
      std::fprintf(stderr, "usage: kp_elrs PREFIX.pk48 [--start S] [--seconds S] [--every S] [--chunk-ms MS] [-v]\n");
      return 2;
    }
  }
  if (path.empty()) {
    std::fprintf(stderr, "usage: kp_elrs PREFIX.pk48 [--start S] [--seconds S] [--every S] [--chunk-ms MS] [-v]\n");
    return 2;
  }
  IqFile f;
  if (!f.open(path)) {
    std::fprintf(stderr, "%s: cannot read it\n", path.c_str());
    return 1;
  }
  const std::string base = path.substr(0, path.rfind('.'));
  std::ifstream m(base + ".json");
  const std::string meta((std::istreambuf_iterator<char>(m)), {});
  const double fs = json_number(meta, "sample_rate"), centre = json_number(meta, "centre_hz");
  if (!(fs > 0) || !(centre > 0)) {
    std::fprintf(stderr, "%s.json: no sample_rate or centre_hz\n", base.c_str());
    return 1;
  }
  BankNumbers banks;
  banks.read(base + ".seq");
  for (size_t i = 1; i < banks.seq.size(); i++)
    if (banks.missing_before(i)) {
      std::fprintf(stderr, "note: the stream lost banks in this recording: times after them are off\n");
      break;
    }
  std::printf("%s: %.0f MS/s, hardware centre %.1f MHz\n", path.c_str(), fs / 1e6, centre / 1e6);
  const uint64_t first = static_cast<uint64_t>(start * fs);
  if (!f.seek(first)) {
    std::fprintf(stderr, "--start is past the end\n");
    return 1;
  }
  const size_t chunk = static_cast<size_t>(chunk_ms * 1e-3 * fs);
  std::vector<int16_t> raw(2 * chunk);
  std::vector<cf> x(chunk);
  ElrsWatch w;
  const double span = 0.4125 * fs;  // radio.cpp's kEdge at 40 MS/s: the flat part of the stream
  uint64_t at = first, end = first + static_cast<uint64_t>(seconds * fs);
  double next_report = start + every;
  size_t shown = 0;
  while (at < end) {
    const size_t got = f.read(raw.data(), std::min<uint64_t>(chunk, end - at));
    if (!got) break;
    for (size_t i = 0; i < got; i++) x[i] = cf(raw[2 * i] / 16.f, raw[2 * i + 1] / 16.f);
    w.add(x.data(), got, fs, centre, span, at * 1e6 / fs);
    at += got;
    const double t = at / fs;
    if (verbose)
      for (; shown < w.bursts().size(); shown++) {
        const ElrsBurst &b = w.bursts()[shown];
        std::printf("  burst %9.2f ms  %7.2f MHz  %6.0f us  %4.1f dB\n", b.t_us / 1e3, b.mhz, b.dur_us, b.peak_db);
      }
    if (t >= next_report) {
      next_report += every;
      if (const auto l = w.link())
        std::printf("%6.2f s: ELRS %.1f Hz, packets %.0f us, %d a hop, %d channels %.1f-%.1f MHz, %.0f dB\n", t,
                    l->rate_hz, l->packet_us, l->packets_per_hop, l->channels, l->lo_mhz, l->hi_mhz, l->peak_db);
      else
        std::printf("%6.2f s: no ELRS (%zu bursts)\n", t, w.bursts().size());
      // the bursts list is pruned from the front: what was shown is counted again from its end
      shown = w.bursts().size();
    }
  }
  return 0;
}
