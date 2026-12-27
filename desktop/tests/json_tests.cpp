// app/json.h: what is read of a text, what a broken one gives, and that nothing in it can hurt.
#include "app/json.h"

#include <cmath>

#include "checks.h"

using kp::desk::Json;
using kp::desk::json_quoted;

namespace {
Json of(const std::string &s) {
  std::string why;
  const auto j = Json::parse(s, &why);
  if (!j) std::fprintf(stderr, "not read (%s): %s\n", why.c_str(), s.c_str()), g_failed++;
  return j ? *j : Json{};
}

void values_and_their_defaults() {
  const Json j = of(R"( {"a": 1, "b": -2.5e1, "t": true, "f": false, "n": null, "s": "x",
    "o": {"in": [1, 2, {"deep": 3}]}, "e": [], "eo": {}} )");
  SAME(j["a"].whole(), 1);
  SAME(j["b"].num(), -25.0);
  SAME(j["t"].flag(), true);
  SAME(j["f"].flag(true), false);
  SAME(j["s"].str(), "x");
  SAME(j["o"]["in"].at(2)["deep"].whole(), 3);
  SAME(j["o"]["in"].items().size(), size_t{3});
  SAME(j["e"].items().size() + j["eo"].members().size(), size_t{0});
  CHECK(j.has("a") && !j.has("n") && !j.has("z"));
  // missing, or of another type
  SAME(j["z"].num(7), 7.0);
  SAME(j["z"]["y"].at(9)["x"].whole(-1), -1);
  SAME(j["s"].num(7), 7.0);
  SAME(j["s"].whole(7), 7);
  SAME(j["a"].flag(true), true);
  SAME(j["a"].str("no"), "no");
  SAME(j["n"].str("no"), "no");
  SAME(j["a"].items().size(), size_t{0});
  SAME(of(R"({"a":1,"a":2})")["a"].whole(), 2);
}

void numbers() {
  for (const double x : {0.0, 0.1, 5769.2e6, 59.94, 1e-7, 12345678.125, 0.30000001192092896, 1.7976931348623157e308,
                         5e-324, 1e22, 123e-30}) {
    char s[64];
    std::snprintf(s, sizeof s, "%.17g", x);
    const double got = of(s).num(-1);
    g_checks++;
    // (to the last bit but one: a setting or a figure asks for no more)
    if (!(std::fabs(got - x) <= std::fabs(x) * 1e-15) && std::fabs(got - x) > 1e-300) {
      std::fprintf(stderr, "%s is read as %.17g\n", s, got);
      g_failed++;
    }
  }
  SAME(of("0.1").num(), 0.1);
  SAME(of("9223372036854775807").whole(), INT64_MAX);
  SAME(of("9007199254740993").whole(), int64_t{9007199254740993});  // more than a double tells apart
  SAME(of("1e300").whole(), INT64_MAX);
  SAME(of("-1e300").whole(), INT64_MIN);
  SAME(of("1.9").whole(), 1);
  SAME(of("-1.9").whole(), -1);
  // what C libraries print for a double that is none reads as no number
  for (const char *none : {"nan", "-nan", "-nan(ind)", "inf", "-inf", "1e999"}) {
    SAME(of(std::string("{\"x\":") + none + ",\"y\":2}")["x"].num(), 0.0);
    SAME(of(std::string("{\"x\":") + none + ",\"y\":2}")["y"].whole(), 2);
    CHECK(std::isnan(of(none).num(NAN)));
  }
}

void strings() {
  SAME(of(R"("a\"b\\c\/d\b\f\n\r\t")").str(), "a\"b\\c/d\b\f\n\r\t");
  SAME(of(R"("\u00b0C \u2212 \ud83d\ude00")").str(), "°C − 😀");
  SAME(of(R"("\ud83d x \ude00 \ud83d\u0041")").str(), "\uFFFD x \uFFFD \uFFFD" "A");  // halves of a pair
  const std::string all = std::string("a\"b\\c\n\t\x01 /é😀", 17);
  SAME(of(json_quoted(all)).str(), all);
  SAME(json_quoted("a\"\n\x01"), "\"a\\\"\\n\\u0001\"");
  const char *kept = R"({"a": [1.50, "x\n", null, true], "b": {}})";
  SAME(of(kept).text(), kept);
}

void broken_texts() {
  for (const char *s : {"",           " ",       "{",         "}",         "[",          "[1",    "[1,",   "[1,]",
                        "{\"a\"",     "{\"a\":", "{\"a\":1",  "{\"a\":1,", "{\"a\":1,}", "{a:1}", "{1:1}", "\"",
                        "\"a",        "\"\\",    "\"\\q\"",   "\"\\u12\"", "\"\\u12",    "tru",   "nul",   "-",
                        "1.",         "1e",      "1e+",       ".5",        "+1",         "0x10",  "1 2",   "{} x",
                        "{\"a\":1}}", "[1 2]",   "{\"a\" 1}", "\"a\nb\"",  "'a'",        "nano"}) {
    g_checks++;
    if (Json::parse(s)) std::fprintf(stderr, "read, and should not be: %s\n", s), g_failed++;
  }
  // cut short anywhere, a status is no status (and nothing is read past its end)
  const std::string whole =
      R"({"mode":"watch","video":{"locked":true,"std":"NTSC \u00b0"},"p":[{"mhz":5769.2},nan,-1e5]})";
  CHECK(Json::parse(whole).has_value());
  for (size_t n = 0; n < whole.size(); n++) CHECK(!Json::parse(std::string(whole, 0, n)));
  // as deep as anything the app reads, and far deeper than the stack would take
  CHECK(Json::parse(std::string(20, '[') + std::string(20, ']')).has_value());
  CHECK(!Json::parse(std::string(1'000'000, '[')));
  std::string objects;
  for (int i = 0; i < 100'000; i++) objects += "{\"a\":";
  CHECK(!Json::parse(objects));
  std::string why;
  Json::parse("{\"a\":1,}", &why);
  SAME(why, "a member without a name at byte 7");
}
}  // namespace

int main() {
  values_and_their_defaults();
  numbers();
  strings();
  broken_texts();
  return done("json_tests");
}
