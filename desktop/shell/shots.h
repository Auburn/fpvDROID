// fpvDROID desktop: what is on the screen, picture and menu, as a PNG file: for --shot, which the tests and the guide's
// pictures are made with. A Display stands in front of the system's own and keeps what that one is given; the picture
// is read back from the system's where it can be, and else worked out by compose_reference.
#pragma once
#include <memory>
#include <string>

#include "display/screen.h"

namespace kp::desk {

class Shots {
public:
  Shots();
  ~Shots();
  Screen::Factory factory();           // make_display's, with such a Display in front (this outlives them)
  void take(const std::string &file);  // at the next present (Screen::redraw brings one)

private:
  struct Wish;
  std::shared_ptr<Wish> _wish;
};

}  // namespace kp::desk
