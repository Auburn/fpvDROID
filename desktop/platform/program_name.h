// fpvDROID desktop, Windows and Linux: what a running program is called in a sentence for the user. By its file alone:
// never a path, a window's title, a command line or a user.
#pragma once
#include <string>

namespace kp::desk {

// The name its maker gives it ("Google Chrome"; Linux knows none), else its file's ("PlayRX"). "": it may not be looked
// into, or is gone, or neither can_be_read(). pid: Windows' DWORD, Linux' pid_t.
std::string program_name(unsigned long pid);

// Whether the menu can show a name (UTF-8): its font, Inter, has the Latin, Greek and Cyrillic letters. In place of Chinese
// ones, say, there would be a row of question marks, and "????? is using the adapter" helps nobody.
inline bool can_be_read(const std::string &name) {
  bool any = false;
  for (size_t i = 0; i < name.size(); i++) {
    const auto at = [&](size_t k) { return k < name.size() ? static_cast<unsigned char>(name[k]) : 0; };
    const int c = at(i), next = at(i + 1);
    // up to U+04FF, and from U+1E00 (more Latin and Greek) to U+213F (the dashes, quotes and signs)
    if (c < ' ' || c == 0x7f || (c >= 0xd4 && !(c == 0xe1 && next >= 0xb8) && !(c == 0xe2 && next <= 0x84))) return false;
    any = any || c > ' ';
  }
  return any;
}

}  // namespace kp::desk
