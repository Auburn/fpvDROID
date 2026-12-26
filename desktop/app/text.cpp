// fpvDROID desktop: the app's words. See text.h, and tools/gen_text.cpp for where they come from.
#include "text.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "format_spec.h"
#include "text_format.h"

namespace kp::desk {

namespace {

constexpr const char *kTxt[] = {
#define KP_TXT(name, text) text,
#define KP_PLURAL(name, one, other)
#include "text_table.gen.inc"
#undef KP_TXT
#undef KP_PLURAL
};
struct Forms {
  const char *one, *other;
};
constexpr Forms kPlural[] = {
#define KP_TXT(name, text)
#define KP_PLURAL(name, one, other) {one, other},
#include "text_table.gen.inc"
#undef KP_TXT
#undef KP_PLURAL
};
static_assert(std::size(kTxt) == kTxts && std::size(kPlural) == kPlurals);

// |x| to `decimals` places. Through whole numbers, not printf, which writes a comma where the system's language does.
std::string digits_of(double x, int decimals) {
  constexpr double kExact = 1e15;  // up to here a double still tells a whole number from the next
  const double shifted = std::fabs(x) * std::pow(10.0, decimals);
  if (!(shifted < kExact)) {  // no figure of the app's; still no nonsense
    char big[400];
    std::snprintf(big, sizeof big, "%.0f", std::fabs(x));
    return big;
  }
  // (a hair up: 0.15 is stored as a little less than itself, and is meant as 0.15)
  std::string s = std::to_string(static_cast<long long>(std::floor(shifted * (1 + 1e-14) + 0.5)));
  if (decimals > 0) {
    if (s.size() <= static_cast<size_t>(decimals)) s.insert(0, static_cast<size_t>(decimals) + 1 - s.size(), '0');
    s.insert(s.size() - static_cast<size_t>(decimals), ".");
  }
  return s;
}

std::string grouped(std::string digits) {
  const size_t point = digits.find('.');
  for (size_t at = point == std::string::npos ? digits.size() : point; at > 3;) digits.insert(at -= 3, ",");
  return digits;
}

// How many characters s has (UTF-8): its bytes but for those that go on with one.
size_t characters(const std::string &s) {
  size_t n = 0;
  for (const char c : s) n += (c & 0xC0) != 0x80;
  return n;
}

// One place filled in; false: `arg` is of another type.
bool place(const FormatSpec &f, const Arg &arg, std::string &out) {
  std::string s;
  bool minus = false;
  if (f.conv == 's') {
    if (const auto *words = std::get_if<std::string>(&arg.v)) s = *words;
    else if (const auto *whole = std::get_if<long long>(&arg.v)) s = std::to_string(*whole);
    else return false;
    if (f.precision >= 0) {
      size_t end = 0;
      for (int left = f.precision; end < s.size(); end++)
        if ((s[end] & 0xC0) != 0x80 && left-- == 0) break;
      s.resize(end);
    }
  } else if (f.conv == 'd') {
    const auto *whole = std::get_if<long long>(&arg.v);
    if (!whole) return false;
    s = std::to_string(*whole);
    minus = s[0] == '-';
    if (minus) s.erase(0, 1);
  } else {
    double x = 0;
    if (const auto *real = std::get_if<double>(&arg.v)) x = *real;
    else if (const auto *whole = std::get_if<long long>(&arg.v)) x = static_cast<double>(*whole);
    else return false;
    if (std::isnan(x)) x = 0;  // (as the radio's status reads one)
    s = digits_of(x, f.precision < 0 ? 6 : f.precision);
    minus = x < 0 && s.find_first_not_of("0.") != std::string::npos;  // -0.2 dB is "0", not "-0"
  }
  if (f.group) s = grouped(std::move(s));
  const std::string sign = minus ? "-" : f.plus ? "+" : "";
  const size_t have = characters(s) + sign.size();
  const size_t pad = static_cast<size_t>(f.width) > have ? static_cast<size_t>(f.width) - have : 0;
  if (f.left) out += sign + s + std::string(pad, ' ');
  else if (f.zero) out += sign + std::string(pad, '0') + s;
  else out += std::string(pad, ' ') + sign + s;
  return true;
}

}  // namespace

std::string fill_in(std::string_view format, std::initializer_list<Arg> args, bool *good) {
  std::string out;
  int next = 0;
  bool all = true;
  for (size_t i = 0; i < format.size(); i++) {
    const FormatSpec f = format[i] == '%' ? format_spec(format.substr(i)) : FormatSpec{};
    if (f.length == 0) {
      out += format[i];
      all = all && format[i] != '%';
      continue;
    }
    if (f.conv == '%') {
      out += '%';
    } else {
      const int n = f.index > 0 ? f.index - 1 : next++;
      if (n >= static_cast<int>(args.size()) || !place(f, args.begin()[n], out)) {
        out += format.substr(i, f.length);
        all = false;
      }
    }
    i += f.length - 1;
  }
  if (good) *good = all;
  return out;
}

const char *raw(Txt id) { return kTxt[static_cast<int>(id)]; }

// With nothing to fill in a text is shown as it stands, as Android does it: its percent signs are single there.
std::string tr(Txt id, std::initializer_list<Arg> args) { return args.size() == 0 ? raw(id) : fill_in(raw(id), args); }

std::string tr(Plural id, long long n, std::initializer_list<Arg> args) {
  const Forms &f = kPlural[static_cast<int>(id)];
  const char *text = n == 1 ? f.one : f.other;
  return args.size() == 0 ? text : fill_in(text, args);
}

}  // namespace kp::desk
