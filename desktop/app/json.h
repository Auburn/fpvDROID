// fpvDROID desktop: JSON read into a value, for what the radio says of itself (Radio::status_json and the like), the
// settings file and GitHub's answer to the update check. Small and unforgiving about the text, forgiving about what is
// in it: broken text is no value at all, and a member that is missing or of another type reads as the default asked
// for.
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace kp::desk {

class Json {
public:
  enum class Kind { Null, Bool, Number, String, Array, Object };
  using Members = std::vector<std::pair<std::string, Json>>;  // in the text's order

  // None: not one JSON value from end to end (why, if given: what is wrong, and where). A bare nan or inf, which the
  // native side prints for a double that is one, is taken for a number.
  static std::optional<Json> parse(std::string_view text, std::string *why = nullptr);

  Kind kind() const { return _kind; }
  bool is(Kind k) const { return _kind == k; }

  // An object's member (the last of that name), an array's item: a null where there is none, so that one may be asked
  // of the other without a look in between: j["hdz"]["blocks"].whole().
  const Json &operator[](std::string_view key) const;
  const Json &at(size_t i) const;
  bool has(std::string_view key) const { return !(*this)[key].is(Kind::Null); }
  const std::vector<Json> &items() const { return _items; }  // an array's; none of anything else
  const Members &members() const { return _members; }        // an object's

  // Finite, always: a nan or inf is as good as none.
  double num(double otherwise = 0) const;
  int64_t whole(int64_t otherwise = 0) const;  // 1.9 is 1; as far as 64 bits go
  bool flag(bool otherwise = false) const { return _kind == Kind::Bool ? _bool : otherwise; }
  std::string str(std::string otherwise = {}) const { return _kind == Kind::String ? _string : std::move(otherwise); }

  std::string text() const;  // as JSON again, on one line

private:
  friend class JsonReader;
  Kind _kind = Kind::Null;
  bool _bool = false;
  double _number = 0;
  std::string _string;  // a string; a number as it was written
  std::vector<Json> _items;
  Members _members;
};

// s as a JSON string, its quotes included.
std::string json_quoted(std::string_view s);

}  // namespace kp::desk
