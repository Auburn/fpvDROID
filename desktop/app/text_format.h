// fpvDROID desktop: a text's places filled in, as Android's getString(id, args) does it (text.h has tr(), which is what
// the app calls; the tests ask here, to hear when it could not be done).
#pragma once
#include <string>
#include <string_view>

#include "text.h"

namespace kp::desk {

// `format` with `args` in its places. A number is written alike on every system and in every language of it: a point
// before its decimals, a half rounded away from zero (as Java does; printf rounds 26.5 to 26). good, if it is given:
// false when a place had no argument, or one of another type (words for a number, 1.5 for %d); that place is left as it
// stands.
std::string fill_in(std::string_view format, std::initializer_list<Arg> args, bool *good = nullptr);

}  // namespace kp::desk
