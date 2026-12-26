// gen_text ANDROID.xml DESKTOP.xml FOLDER: the desktop app's words, made when it is built: the Android app's
// strings.xml, and over it the desktop's own res/strings.xml, where a name both have replaces the text and a new one
// adds it. Writes
//   FOLDER/text_ids.gen.h      enum class Txt and Plural, a name each, with its text beside it
//   FOLDER/text_table.gen.inc  KP_TXT(name, "text") and KP_PLURAL(name, "one", "other") in the same order
// It reads what those files hold and no more: <string>, <plurals> and <string-array> (NAME_0, NAME_1 ...), their texts
// as Android's own compiler (aapt2) takes them. Anything else, or a text it would show otherwise than Android, is said
// with its file and line, and the build ends there.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "../app/format_spec.h"

namespace {

using kp::desk::FormatSpec;
using kp::desk::format_spec;

bool space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }
bool name_char(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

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

// A text by its name: a string's `other`, or both forms of a plural.
struct Text {
  std::string name;
  bool plural = false;
  std::string one, other;
};

// All the texts, in the order they came; a later file's take the place of an earlier one's.
struct Texts {
  std::vector<Text> list;
  std::map<std::string, size_t> by_name;
};

struct Tag {
  size_t at = 0;  // where it begins
  std::string name;
  std::map<std::string, std::string> attributes;
  bool closes = false;  // </name>
  bool empty = false;   // <name/>
};

class File {
public:
  File(std::string path, std::string text) : _path(std::move(path)), _s(std::move(text)) {
    if (_s.starts_with("\xEF\xBB\xBF")) _at = 3;
  }

  void read_into(Texts &texts) {
    std::map<std::string, size_t> here;  // the names of this file alone: one twice is a mistake
    const Tag root = tag();
    if (root.name != "resources" || root.closes) fail("not a <resources> file", root.at);
    if (root.empty) return;
    for (;;) {
      const Tag t = tag();
      if (t.closes) {
        if (t.name != "resources") fail("</" + t.name + "> closes nothing", t.at);
        return;
      }
      if (t.name == "string") {
        add(texts, here, t, {name_of(t), false, "", text_of(t)});
      } else if (t.name == "plurals") {
        add(texts, here, t, plural_of(t));
      } else if (t.name == "string-array") {
        int i = 0;
        items_of(t, [&](const Tag &item) {
          add(texts, here, item, {name_of(t) + "_" + std::to_string(i++), false, "", text_of(item)});
        });
      } else {
        fail("<" + t.name + "> is none of <string>, <plurals>, <string-array>", t.at);
      }
    }
  }

private:
  [[noreturn]] void fail(const std::string &what, size_t at) const {
    int line = 1;
    for (size_t i = 0; i < at && i < _s.size(); i++) line += _s[i] == '\n';
    throw std::runtime_error(_path + ":" + std::to_string(line) + ": error: " + what);
  }

  bool ahead(std::string_view what) const { return std::string_view(_s).substr(_at).starts_with(what); }

  // The end of what began at `from`, after its closing `end`.
  void skip_to(std::string_view end, size_t from) {
    const size_t e = _s.find(end, _at);
    if (e == std::string::npos) fail("it has no end (" + std::string(end) + ")", from);
    _at = e + end.size();
  }

  void skip_space() {
    while (_at < _s.size() && space(_s[_at])) _at++;
  }

  // Comments, <?xml ...?> and the space between tags: false when it is something else.
  bool skip_aside() {
    if (ahead("<!--")) {
      const size_t from = _at;
      _at += 4;
      skip_to("-->", from);
      return true;
    }
    if (ahead("<?")) {
      skip_to("?>", _at);
      return true;
    }
    return false;
  }

  // The next tag, with nothing but space and comments before it.
  Tag tag() {
    do skip_space();
    while (skip_aside());
    if (_at >= _s.size()) fail("the file ends in the middle of it", _s.size());
    if (_s[_at] != '<') fail("text outside a <string>", _at);
    return tag_here();
  }

  Tag tag_here() {
    Tag t;
    t.at = _at++;
    if (_at < _s.size() && _s[_at] == '/') {
      t.closes = true;
      _at++;
    }
    t.name = word();
    if (t.name.empty()) fail("a tag without a name (a < in a text is written &lt;)", t.at);
    for (;;) {
      skip_space();
      if (ahead("/>")) {
        t.empty = true;
        _at += 2;
        return t;
      }
      if (ahead(">")) {
        _at++;
        return t;
      }
      const std::string key = word();
      skip_space();
      if (key.empty() || !ahead("=")) fail("<" + t.name + "> has no end, or something in it is no attribute", t.at);
      _at++;
      skip_space();
      const char quote = _at < _s.size() ? _s[_at] : 0;
      if (quote != '"' && quote != '\'') fail(key + "= without quotes", t.at);
      const size_t from = ++_at;
      skip_to({&quote, 1}, t.at);
      t.attributes[key] = decoded(from, _at - 1);
    }
  }

  // A name of XML's: "string-array", "xliff:g".
  std::string word() {
    const size_t from = _at;
    while (_at < _s.size() && (name_char(_s[_at]) || std::strchr("-.:", _s[_at]))) _at++;
    return _s.substr(from, _at - from);
  }

  // _s[from, to) with its entities as the characters they stand for.
  std::string decoded(size_t from, size_t to) const {
    static const std::map<std::string, uint32_t, std::less<>> kNamed = {
        {"amp", '&'}, {"lt", '<'}, {"gt", '>'}, {"quot", '"'}, {"apos", '\''}};
    std::string out;
    for (size_t i = from; i < to; i++) {
      if (_s[i] != '&') {
        out += _s[i];
        continue;
      }
      const size_t end = _s.find(';', i);
      if (end == std::string::npos || end >= to || end - i > 10)
        fail("an & that begins no entity (it is written &amp;)", i);
      const std::string e = _s.substr(i + 1, end - i - 1);
      uint32_t c = 0;
      if (const auto named = kNamed.find(e); named != kNamed.end()) {
        c = named->second;
      } else if (e.size() > 1 && e[0] == '#') {
        const bool hex = e[1] == 'x';
        char *stop = nullptr;
        c = static_cast<uint32_t>(std::strtoul(e.c_str() + (hex ? 2 : 1), &stop, hex ? 16 : 10));
        if (*stop) c = 0;
      }
      if (c == 0 || c > 0x10FFFF || (c >= 0xD800 && c < 0xE000)) fail("&" + e + "; stands for nothing", i);
      put_utf8(out, c);
      i = end;
    }
    return out;
  }

  std::string name_of(const Tag &t) const {
    const auto n = t.attributes.find("name");
    if (n == t.attributes.end()) fail("<" + t.name + "> without a name", t.at);
    std::string name = n->second;
    for (char &c : name)
      if (c == '.') c = '_';  // as Android's R has it
    bool good = !name.empty() && !(name[0] >= '0' && name[0] <= '9');
    for (const char c : name) good = good && name_char(c);
    if (!good) fail("\"" + n->second + "\" is no name a program can use", t.at);
    return name;
  }

  // What is between <t> and </t>, as it is shown. Tags in it (<b>, <xliff:g>) are left out, what they hold is kept.
  std::string text_of(const Tag &t) {
    std::string raw;
    std::vector<std::string> open;
    if (!t.empty) open.push_back(t.name);
    while (!open.empty()) {
      if (_at >= _s.size()) fail("<" + t.name + "> has no end", t.at);
      if (ahead("<![CDATA[")) {
        const size_t from = _at + 9;
        skip_to("]]>", _at);
        raw += _s.substr(from, _at - 3 - from);
      } else if (skip_aside()) {
      } else if (_s[_at] == '<') {
        const Tag in = tag_here();
        if (in.closes) {
          if (in.name != open.back()) fail("</" + in.name + "> where <" + open.back() + "> is open", in.at);
          open.pop_back();
        } else if (!in.empty) {
          open.push_back(in.name);
        }
      } else {
        const size_t from = _at;
        while (_at < _s.size() && _s[_at] != '<') _at++;
        raw += decoded(from, _at);
      }
    }
    std::string out = shown(raw, t.at);
    check_formats(out, t.at);
    return out;
  }

  // Android's rules for a text: space is folded to one blank and taken off the ends, but for what stands in double
  // quotes, which themselves are not shown; and a backslash before what would otherwise be read so.
  std::string shown(std::string_view raw, size_t at) const {
    while (!raw.empty() && space(raw.front())) raw.remove_prefix(1);
    while (!raw.empty() && space(raw.back())) raw.remove_suffix(1);
    std::string out;
    bool quoted = false, blank = false;
    for (size_t i = 0; i < raw.size(); i++) {
      const char c = raw[i];
      if (!quoted && space(c)) {
        if (!blank) out += ' ';
        blank = true;
        continue;
      }
      blank = false;
      if (c == '"') {
        quoted = !quoted;
      } else if (c == '\'' && !quoted) {
        fail("an apostrophe needs a backslash: \\'", at);
      } else if (c == '\\') {
        const char e = ++i < raw.size() ? raw[i] : 0;
        if (e == 'n') {
          out += '\n';
        } else if (e == 't') {
          out += '\t';
        } else if (e == 'u') {
          uint32_t code = 0;
          for (int k = 0; k < 4; k++) {
            const char h = ++i < raw.size() ? raw[i] : 0;
            const int v = h >= '0' && h <= '9'   ? h - '0'
                          : h >= 'a' && h <= 'f' ? h - 'a' + 10
                          : h >= 'A' && h <= 'F' ? h - 'A' + 10
                                                 : -1;
            if (v < 0) fail("\\u without four hexadecimal digits", at);
            code = code * 16 + static_cast<uint32_t>(v);
          }
          if (code == 0 || (code >= 0xD800 && code < 0xE000)) fail("\\u of no character", at);
          put_utf8(out, code);
        } else if (e != 0 && std::strchr("'\"\\@?#", e)) {
          out += e;
        } else {
          fail(std::string("a backslash before ") + (e ? std::string(1, e) : "nothing") + " says nothing", at);
        }
      } else {
        out += c;
      }
    }
    if (quoted) fail("a double quote that is not closed (one to be shown is written \\\")", at);
    return out;
  }

  // Every % of it is one tr() can fill in. A text with nothing to fill in is shown as it stands: its percent signs are
  // single.
  void check_formats(const std::string &text, size_t at) const {
    bool fills = false, twice = false;
    std::string bad;
    for (size_t i = 0; i < text.size(); i++) {
      if (text[i] != '%') continue;
      const FormatSpec s = format_spec(std::string_view(text).substr(i));
      if (s.length == 0) {
        if (bad.empty()) bad = text.substr(i, 6);
        continue;
      }
      (s.conv == '%' ? twice : fills) = true;
      i += s.length - 1;
    }
    if (fills && !bad.empty())
      fail("\"" + bad + "\" cannot be filled in (a percent sign beside %1$s and the like is written %%)", at);
    if (!fills && twice) fail("%% in a text with nothing to fill in: a single % there", at);
  }

  // Each <item> of t: each(item) reads its text.
  template <class Each>
  void items_of(const Tag &t, Each each) {
    while (!t.empty) {
      const Tag i = tag();
      if (i.closes && i.name == t.name) return;
      if (i.name != "item" || i.closes) fail("<" + i.name + "> in <" + t.name + ">", i.at);
      each(i);
    }
  }

  Text plural_of(const Tag &t) {
    Text p{name_of(t), true, "", ""};
    bool one = false, other = false;
    items_of(t, [&](const Tag &i) {
      const auto q = i.attributes.find("quantity");
      const std::string quantity = q == i.attributes.end() ? "" : q->second;
      if (quantity != "one" && quantity != "other")
        fail("quantity \"" + quantity + "\": English counts by one and other", i.at);
      bool &seen = quantity == "one" ? one : other;
      if (seen) fail("two texts for quantity \"" + quantity + "\"", i.at);
      seen = true;
      (quantity == "one" ? p.one : p.other) = text_of(i);
    });
    if (!other) fail("<plurals> without a text for quantity \"other\"", t.at);
    if (!one) p.one = p.other;
    return p;
  }

  void add(Texts &texts, std::map<std::string, size_t> &here, const Tag &t, Text text) const {
    if (!here.emplace(text.name, t.at).second) fail("a second \"" + text.name + "\"", t.at);
    const auto [was, fresh] = texts.by_name.emplace(text.name, texts.list.size());
    if (fresh) {
      texts.list.push_back(std::move(text));
      return;
    }
    Text &old = texts.list[was->second];
    if (old.plural != text.plural)
      fail("\"" + text.name + "\" is a <" + (old.plural ? "plurals" : "string") + "> in the file before", t.at);
    old = std::move(text);
  }

  std::string _path, _s;
  size_t _at = 0;
};

// `text` as a C++ string literal. On one line, and never ending in a backslash: it also stands in a // comment.
std::string literal(const std::string &text) {
  std::string out = "\"";
  for (const char c : text) {
    if (c == '\n') out += "\\n";
    else if (c == '\t') out += "\\t";
    else if (c == '"' || c == '\\') out += {'\\', c};
    else out += c;
  }
  return out + "\"";
}

std::string read(const std::string &path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) throw std::runtime_error(path + ": error: cannot be read");
  return {std::istreambuf_iterator<char>(in), {}};
}

void write(const std::string &path, const std::string &text) {
  std::ofstream out(path, std::ios::binary);
  out << text;
  out.close();
  if (!out) throw std::runtime_error(path + ": error: cannot be written");
}

void generate(const std::string &android, const std::string &desktop, const std::string &folder) {
  Texts texts;
  File(android, read(android)).read_into(texts);
  File(desktop, read(desktop)).read_into(texts);

  const std::string made = "// Made by desktop/tools/gen_text.cpp from the two strings.xml: a change here is lost.\n";
  std::string strings, plurals, table = made;
  int n = 0, m = 0;
  for (const Text &t : texts.list) {
    if (t.plural) {
      plurals += "  " + t.name + ",  // " + literal(t.other) + "\n";
      table += "KP_PLURAL(" + t.name + ", " + literal(t.one) + ", " + literal(t.other) + ")\n";
      m++;
    } else {
      strings += "  " + t.name + ",  // " + literal(t.other) + "\n";
      table += "KP_TXT(" + t.name + ", " + literal(t.other) + ")\n";
      n++;
    }
  }
  write(folder + "/text_ids.gen.h",
        made + "#pragma once\n\nnamespace kp::desk {\n\nenum class Txt {\n" + strings +
            "};\ninline constexpr int kTxts = " + std::to_string(n) + ";\n\nenum class Plural {\n" + plurals +
            "};\ninline constexpr int kPlurals = " + std::to_string(m) + ";\n\n}  // namespace kp::desk\n");
  write(folder + "/text_table.gen.inc", table);
}
}  // namespace

int main(int argc, char **argv) {
  if (argc != 4) {
    std::fprintf(stderr, "usage: gen_text ANDROID.xml DESKTOP.xml FOLDER\n");
    return 2;
  }
  try {
    generate(argv[1], argv[2], argv[3]);
  } catch (const std::exception &e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
  }
  return 0;
}
