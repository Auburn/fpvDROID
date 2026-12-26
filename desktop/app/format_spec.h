// fpvDROID desktop: one place to be filled in of a text's format, as Android writes them (java.util.Formatter): the
// part of them the texts use, %s %d %f with an argument's number, flags, width and precision. Read here for tr()
// (text.cpp) and for tools/gen_text.cpp, which stops the build at one that tr() could not fill in.
#pragma once
#include <cstddef>
#include <string_view>

namespace kp::desk {

struct FormatSpec {
  int index = 0;  // which argument, from 1; 0: the next in turn
  bool left = false, plus = false, zero = false, group = false;  // - + 0 ,
  int width = 0, precision = -1;
  char conv = 0;      // 's', 'd', 'f'; '%': a percent sign (%%)
  size_t length = 0;  // of all of it in the format; 0: this is none
};

// The one that `text` begins with (its '%' first).
constexpr FormatSpec format_spec(std::string_view text) {
  constexpr size_t kLongest = 3;  // digits of a number: more is a slip of the pen
  size_t at = 1;
  const auto digit = [&] { return at < text.size() && text[at] >= '0' && text[at] <= '9'; };
  const auto number = [&] {
    int n = 0;
    for (const size_t from = at; digit() && at - from < kLongest; at++) n = n * 10 + (text[at] - '0');
    return n;
  };
  FormatSpec s;
  if (text.size() < 2 || text[0] != '%') return {};
  if (text[1] == '%') {
    s.conv = '%';
    s.length = 2;
    return s;
  }
  if (digit() && text[at] != '0') {
    const size_t from = at;
    s.index = number();
    if (at < text.size() && text[at] == '$') {
      at++;
    } else {  // it was the width
      s.index = 0;
      at = from;
    }
  }
  for (bool more = true; more && at < text.size();) {
    switch (text[at]) {
      case '-': s.left = true; break;
      case '+': s.plus = true; break;
      case '0': s.zero = true; break;
      case ',': s.group = true; break;
      default: more = false; continue;
    }
    at++;
  }
  s.width = number();
  if (at < text.size() && text[at] == '.') {
    at++;
    if (!digit()) return {};
    s.precision = number();
  }
  if (at >= text.size()) return {};
  const char c = text[at];
  if (c != 's' && c != 'd' && c != 'f') return {};
  // what Java refuses, tr() does too: a whole number has no precision, and words have no sign
  if (c == 'd' && s.precision >= 0) return {};
  if (c == 's' && (s.plus || s.zero || s.group)) return {};
  s.conv = c;
  s.length = at + 1;
  return s;
}

}  // namespace kp::desk
