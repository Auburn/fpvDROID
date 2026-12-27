// fpvDROID desktop: JSON read into a value. See json.h.
#include "json.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace kp::desk {

namespace {
const Json kNone;

void put_utf8(std::string &out, uint32_t c) {
  if (c < 0x80) {
    out += static_cast<char>(c);
  } else if (c < 0x800) {
    out += {static_cast<char>(0xC0 | c >> 6), static_cast<char>(0x80 | (c & 63))};
  } else if (c < 0x10000) {
    out += {static_cast<char>(0xE0 | c >> 12), static_cast<char>(0x80 | (c >> 6 & 63)),
            static_cast<char>(0x80 | (c & 63))};
  } else {
    out += {static_cast<char>(0xF0 | c >> 18), static_cast<char>(0x80 | (c >> 12 & 63)),
            static_cast<char>(0x80 | (c >> 6 & 63)), static_cast<char>(0x80 | (c & 63))};
  }
}

// The value of s, a number as JSON writes them. Not strtod: that takes a comma for the point where the system's
// language has one, once anything in the process has set the C library to it.
double value_of(std::string_view s) {
  const bool minus = s.starts_with('-');
  size_t i = minus;
  // the digits as one whole number, as many as it holds, and how far its point is from their end
  uint64_t digits = 0;
  int exponent = 0;
  bool point = false;
  for (; i < s.size() && s[i] != 'e' && s[i] != 'E'; i++) {
    if (s[i] == '.') {
      point = true;
      continue;
    }
    if (digits < std::numeric_limits<uint64_t>::max() / 10 - 1) {
      digits = digits * 10 + static_cast<uint64_t>(s[i] - '0');
      exponent -= point;
    } else {
      exponent += !point;
    }
  }
  if (i < s.size()) {
    const bool down = i + 1 < s.size() && s[i + 1] == '-';
    int e = 0;
    for (i++; i < s.size(); i++)
      if (s[i] >= '0' && s[i] <= '9' && e < 10000) e = e * 10 + (s[i] - '0');
    exponent += down ? -e : e;
  }
  // (a division by a power of ten that a double holds exactly, 0.1 as 1 / 10, rounds as the number's own digits do)
  double v = static_cast<double>(digits);
  if (digits == 0) v = 0;
  else if (exponent < 0 && exponent >= -22) v /= std::pow(10.0, -exponent);
  else if (exponent < -22) v = v / 1e22 * std::pow(10.0, exponent + 22);
  else v *= std::pow(10.0, exponent);
  return minus ? -v : v;
}
}  // namespace

class JsonReader {
public:
  explicit JsonReader(std::string_view s) : _s(s) {}

  std::optional<Json> read(std::string *why) {
    if (_s.starts_with("\xEF\xBB\xBF")) _at = 3;
    Json v;
    if (value(v, 0)) {
      space();
      if (_at == _s.size()) return v;
      wrong("something after its end");
    }
    if (why) *why = std::string(_wrong) + " at byte " + std::to_string(_at);
    return std::nullopt;
  }

private:
  static constexpr int kDeepest = 32;  // values within values: nothing the app reads goes past 4, and each takes stack

  bool wrong(const char *what) {
    if (!*_wrong) _wrong = what;
    return false;
  }

  void space() {
    while (_at < _s.size() && (_s[_at] == ' ' || _s[_at] == '\t' || _s[_at] == '\n' || _s[_at] == '\r')) _at++;
  }

  bool take(std::string_view what) {
    if (!_s.substr(_at).starts_with(what)) return false;
    _at += what.size();
    return true;
  }

  bool value(Json &v, int depth) {
    if (depth > kDeepest) return wrong("too many values within values");
    space();
    if (_at >= _s.size()) return wrong("it ends in the middle");
    switch (_s[_at]) {
      case '{': return object(v, depth);
      case '[': return array(v, depth);
      case '"': v._kind = Json::Kind::String; return string(v._string);
      default: return word(v);
    }
  }

  bool object(Json &v, int depth) {
    v._kind = Json::Kind::Object;
    _at++;
    space();
    if (take("}")) return true;
    for (;;) {
      space();
      if (_at >= _s.size() || _s[_at] != '"') return wrong("a member without a name");
      auto &[key, member] = v._members.emplace_back();
      if (!string(key)) return false;
      space();
      if (!take(":")) return wrong("no : after a member's name");
      if (!value(member, depth + 1)) return false;
      space();
      if (take("}")) return true;
      if (!take(",")) return wrong("neither , nor } after a member");
    }
  }

  bool array(Json &v, int depth) {
    v._kind = Json::Kind::Array;
    _at++;
    space();
    if (take("]")) return true;
    for (;;) {
      if (!value(v._items.emplace_back(), depth + 1)) return false;
      space();
      if (take("]")) return true;
      if (!take(",")) return wrong("neither , nor ] after an item");
    }
  }

  bool hex4(uint32_t &c) {
    c = 0;
    if (_s.size() - _at < 4) return wrong("\\u without its four digits");
    for (int i = 0; i < 4; i++) {
      const char h = _s[_at++];
      const int d = h >= '0' && h <= '9'   ? h - '0'
                    : h >= 'a' && h <= 'f' ? h - 'a' + 10
                    : h >= 'A' && h <= 'F' ? h - 'A' + 10
                                           : -1;
      if (d < 0) return wrong("\\u without its four digits");
      c = c * 16 + static_cast<uint32_t>(d);
    }
    return true;
  }

  bool string(std::string &out) {
    for (_at++; _at < _s.size();) {
      const char c = _s[_at++];
      if (c == '"') return true;
      if (static_cast<unsigned char>(c) < 0x20) return wrong("a control character in a string");
      if (c != '\\') {
        out += c;
        continue;
      }
      const char e = _at < _s.size() ? _s[_at++] : 0;
      switch (e) {
        case '"': case '\\': case '/': out += e; break;
        case 'b': out += '\b'; break;
        case 'f': out += '\f'; break;
        case 'n': out += '\n'; break;
        case 'r': out += '\r'; break;
        case 't': out += '\t'; break;
        case 'u': {
          uint32_t hi = 0;
          if (!hex4(hi)) return false;
          if (hi >= 0xD800 && hi < 0xDC00 && _s.substr(_at).starts_with("\\u")) {
            const size_t back = _at;
            _at += 2;
            uint32_t lo = 0;
            if (!hex4(lo)) return false;
            if (lo >= 0xDC00 && lo < 0xE000) hi = 0x10000 + ((hi - 0xD800) << 10) + (lo - 0xDC00);
            else _at = back;
          }
          // (half a pair: the sign for a character that is lost)
          put_utf8(out, hi >= 0xD800 && hi < 0xE000 ? 0xFFFD : hi);
          break;
        }
        default: return wrong("a backslash before something else");
      }
    }
    return wrong("a string without its end");
  }

  // true, false, null, a number; or one of the ways C libraries write a double that is none: nan, -nan, nan(ind), inf.
  bool word(Json &v) {
    const size_t from = _at;
    if (take("true") || take("false")) {
      v._kind = Json::Kind::Bool;
      v._bool = _s[from] == 't';
      return true;
    }
    if (take("null")) return true;
    take("-");
    if (take("nan") || take("NaN") || take("inf")) {
      if (take("(ind)") || take("(snan)") || take("inity")) {}
      v._kind = Json::Kind::Number;
      v._number = std::numeric_limits<double>::quiet_NaN();
      return true;
    }
    const auto digits = [&] {
      const size_t first = _at;
      while (_at < _s.size() && _s[_at] >= '0' && _s[_at] <= '9') _at++;
      return _at > first;
    };
    if (!digits()) return wrong("no value where one should be");
    if (take(".") && !digits()) return wrong("a number that ends in its point");
    if (take("e") || take("E")) {
      if (!take("+")) take("-");
      if (!digits()) return wrong("a number that ends in its exponent");
    }
    v._kind = Json::Kind::Number;
    v._string = _s.substr(from, _at - from);
    v._number = value_of(v._string);
    return true;
  }

  std::string_view _s;
  size_t _at = 0;
  const char *_wrong = "";
};

std::optional<Json> Json::parse(std::string_view text, std::string *why) { return JsonReader(text).read(why); }

const Json &Json::operator[](std::string_view key) const {
  for (auto m = _members.rbegin(); m != _members.rend(); ++m)
    if (m->first == key) return m->second;
  return kNone;
}

const Json &Json::at(size_t i) const { return i < _items.size() ? _items[i] : kNone; }

double Json::num(double otherwise) const {
  return _kind == Kind::Number && std::isfinite(_number) ? _number : otherwise;
}

int64_t Json::whole(int64_t otherwise) const {
  if (_kind != Kind::Number || !std::isfinite(_number)) return otherwise;
  constexpr double kEnd = 9223372036854775808.0;  // 2^63
  if (_number >= kEnd) return std::numeric_limits<int64_t>::max();
  if (_number < -kEnd) return std::numeric_limits<int64_t>::min();
  // (a double tells whole numbers apart up to 2^53: a longer one is read from its digits)
  if (std::fabs(_number) > 9e15 && _string.find_first_of(".eE") == std::string::npos)
    return std::strtoll(_string.c_str(), nullptr, 10);
  return static_cast<int64_t>(_number);
}

std::string Json::text() const {
  std::string out;
  switch (_kind) {
    case Kind::Null: return "null";
    case Kind::Bool: return _bool ? "true" : "false";
    case Kind::Number: return _string.empty() ? "null" : _string;
    case Kind::String: return json_quoted(_string);
    case Kind::Array:
      for (const Json &i : _items) out += (out.empty() ? "" : ", ") + i.text();
      return "[" + out + "]";
    case Kind::Object:
      for (const auto &[key, value] : _members)
        out += (out.empty() ? "" : ", ") + json_quoted(key) + ": " + value.text();
      return "{" + out + "}";
  }
  return out;
}

std::string json_quoted(std::string_view s) {
  std::string out = "\"";
  for (const char c : s) {
    if (c == '"' || c == '\\') {
      out += {'\\', c};
    } else if (c == '\n') {
      out += "\\n";
    } else if (static_cast<unsigned char>(c) < 0x20) {
      char u[8];
      std::snprintf(u, sizeof u, "\\u%04x", c);
      out += u;
    } else {
      out += c;
    }
  }
  return out + "\"";
}

}  // namespace kp::desk
