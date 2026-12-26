// fpvDROID desktop: the app's words. Made from the Android app's strings.xml, and res/strings.xml over it, by
// tools/gen_text.cpp when the app is built: Txt::status_scanning is strings.xml's "status_scanning", Plural::link_froze_often
// its <plurals>. The formats are Android's (%1$s, %d, %.1f, %%).
#pragma once
#include <initializer_list>
#include <string>
#include <variant>

#include "text_ids.gen.h"  // enum class Txt, enum class Plural

namespace kp::desk {

struct Arg {
  std::variant<long long, double, std::string> v;
  Arg(int x) : v(static_cast<long long>(x)) {}
  Arg(long x) : v(static_cast<long long>(x)) {}
  Arg(long long x) : v(x) {}
  Arg(unsigned x) : v(static_cast<long long>(x)) {}
  Arg(unsigned long x) : v(static_cast<long long>(x)) {}
  Arg(unsigned long long x) : v(static_cast<long long>(x)) {}
  Arg(double x) : v(x) {}
  Arg(const char *x) : v(std::string(x)) {}
  Arg(std::string x) : v(std::move(x)) {}
};

std::string tr(Txt id, std::initializer_list<Arg> args = {});
std::string tr(Plural id, long long n, std::initializer_list<Arg> args = {});  // n picks the form; it is not an argument itself
const char *raw(Txt id);  // the string as it stands (UTF-8)

inline constexpr const char *kSep = " · ";  // between figures on a line

}  // namespace kp::desk
