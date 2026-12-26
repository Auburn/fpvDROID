// Is there a newer release (app/versions.h): which version is the later, and what is read of GitHub's answer.
#include "app/versions.h"

#include "checks.h"

using namespace kp::desk;

namespace {
void which_is_the_later() {
  CHECK(newer("1.3.0", "1.2.2") && !newer("1.2.2", "1.3.0") && !newer("1.3.0", "1.3.0"));
  CHECK(newer("1.10.0", "1.9.9") && newer("2.0.0", "1.99.99") && newer("1.2.10", "1.2.9"));
  CHECK(newer("1.2.0", "") && newer("1.2.0", "dev"));  // a build of its own
  for (const char *none : {"", "1", "1.2", "1.2.3.4", "1.2.x", "1.2.3-rc1", "v1.2.3", "1..3", " 1.2.3", "123456.0.0"})
    CHECK(!newer(none, "0.0.1"));
}

std::string answer(const std::string &tag, const std::string &more = "") {
  return "{\"url\":\"https://api.github.com/x\",\"tag_name\":\"" + tag + "\",\"draft\":false,\"prerelease\":false" +
         more + ",\"body\":\"words \\\"with\\\" quotes\\r\\n\"}";
}

void githubs_answer() {
  const auto r = release_of(answer(
      "v1.3.0", R"(,"assets":[{"name":"fpvdroid.apk","size":1},{"name":"fpvdroid-windows-x64.zip"},{"size":2}])"));
  CHECK(r.has_value());
  if (r) {
    SAME(r->version, "1.3.0");
    SAME(r->files, (std::vector<std::string>{"fpvdroid.apk", "fpvdroid-windows-x64.zip"}));
    SAME(r->page(), "https://github.com/Auburn/fpvDROID/releases/tag/v1.3.0");
  }
  for (const std::string &none :
       {std::string(), std::string("{}"), std::string("<html>"), answer("main"), answer("1.3.0"), answer("v1.3"),
        std::string(R"({"message":"API rate limit exceeded"})"), std::string(R"({"tag_name":7})"),
        std::string(R"({"tag_name":"v1.3.0","prerelease":true})"),
        std::string(R"({"tag_name":"v1.3.0","draft":true})")})
    CHECK(!release_of(none));
}

void what_the_user_is_told() {
  const std::string latest = answer("v1.3.0");
  SAME(update_to_tell(latest, "1.2.2", ""), "1.3.0");
  SAME(update_to_tell(latest, "1.3.0", ""), "");
  SAME(update_to_tell(latest, "1.4.0", ""), "");
  SAME(update_to_tell(latest, "1.2.2", "1.3.0"), "");       // skipped
  SAME(update_to_tell(latest, "1.2.2", "1.2.9"), "1.3.0");  // one before it was
  SAME(update_to_tell("", "1.2.2", ""), "");
}
}  // namespace

int main() {
  which_is_the_later();
  githubs_answer();
  what_the_user_is_told();
  return done("versions_tests");
}
