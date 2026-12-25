// fpvDROID: a stretch of the stream as FrontEnd::demod() takes it, its samples as large as DecoderOpts::full_scale says
// (a Combiner's: the adapter's counts, 2048): in 32-bit floats, or in 16-bit ones (half.h) where whoever fills it and
// the front end both count in those (FrontEnd::takes_halves()). It says itself which of the two it holds, so that nobody
// in between has to know, and whether the adapter's lines are in it still.
#pragma once

#include <algorithm>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace kp {

using cf = std::complex<float>;

struct IqBlock {
  std::vector<cf> iq;          // in 32-bit floats: I and Q in turn; or, where `half` says so,
  std::vector<uint16_t> r, i;  // in 16-bit ones, as their bits: every I, every Q
  bool half = false;
  // The adapter's DC line is in them still, and its clock's (adapter_lines.h), and demod() is to take them off: one
  // antenna's samples as they came. The combiner takes off each antenna's. (Looked for again in its stream, it is the
  // carrier's own mean that is found and taken off, what Blind spot repair has just put back of it too. MEASURED at 20 MS/s
  // against a stream that never lost any, behind the discriminator: 4.6 kHz rms off for 3.6, in Best 7.2 for 2.8.)
  bool adapter_lines = true;

  // For whoever fills it, first of all: n samples, of the one kind or the other. (What was there is not cleared, and
  // both keep their storage: the kinds may take turns from one bank to the next. 16-bit ones are the combiner's alone.)
  std::vector<cf> &as_floats(size_t n) {
    half = false, adapter_lines = true;
    iq.resize(n);
    return iq;
  }
  void as_halves(size_t n) {
    half = true, adapter_lines = false;
    r.resize(n);
    i.resize(n);
  }
  size_t size() const { return half ? r.size() : iq.size(); }
};

// Samples from a place in the stream on, as an array of every I and one of every Q; and from n samples before that.
template <class T> struct IqAt {
  const T *r, *q;
  IqAt back(int n) const { return {r - n, q - n}; }
};

// n samples of either kind, wherever they are kept: one antenna's in 32-bit floats as they came, or a block's.
struct IqSamples {
  IqSamples(const cf *x, size_t count) : n(count), iq(x) {}
  IqSamples(const IqBlock &b)
      : n(b.size()), iq(b.iq.data()), halves{b.r.data(), b.i.data()}, half(b.half), adapter_lines(b.adapter_lines) {}
  size_t n;
  const cf *iq;             // in 32-bit floats; or, where `half` says so,
  IqAt<uint16_t> halves{};  // in 16-bit ones
  bool half = false;
  bool adapter_lines = true;  // IqBlock::adapter_lines
};

}  // namespace kp
