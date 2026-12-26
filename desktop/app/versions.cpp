// fpvDROID desktop: is there a newer release? See versions.h.
#include "versions.h"

#include <array>

#include "json.h"

namespace kp::desk {

namespace {
// X.Y.Z, each of one to five digits; nothing else.
std::optional<std::array<int, 3>> numbers_of(std::string_view version) {
  std::array<int, 3> n{};
  size_t at = 0;
  for (size_t i = 0; i < n.size(); i++) {
    if (i > 0 && (at >= version.size() || version[at++] != '.')) return std::nullopt;
    const size_t from = at;
    while (at < version.size() && at - from < 5 && version[at] >= '0' && version[at] <= '9')
      n[i] = n[i] * 10 + (version[at++] - '0');
    if (at == from) return std::nullopt;
  }
  return at == version.size() ? std::optional(n) : std::nullopt;
}
}  // namespace

std::string app_version() { return FPVDROID_VERSION; }
std::string app_commit() { return FPVDROID_COMMIT; }
bool release_build() { return FPVDROID_RELEASE; }

std::optional<Release> release_of(const std::string &json) {
  const auto j = Json::parse(json);
  if (!j || (*j)["draft"].flag() || (*j)["prerelease"].flag()) return std::nullopt;
  const std::string tag = (*j)["tag_name"].str();
  if (!tag.starts_with('v') || !numbers_of(std::string_view(tag).substr(1))) return std::nullopt;
  Release r{tag.substr(1), {}};
  for (const Json &a : (*j)["assets"].items())
    if (a["name"].is(Json::Kind::String)) r.files.push_back(a["name"].str());
  return r;
}

bool newer(std::string_view a, std::string_view b) {
  const auto x = numbers_of(a), y = numbers_of(b);
  return x && (!y || *x > *y);
}

std::string update_to_tell(const std::string &json, std::string_view current, std::string_view skipped) {
  const auto latest = release_of(json);
  return latest && newer(latest->version, current) && !(numbers_of(skipped) && !newer(latest->version, skipped))
             ? latest->version
             : "";
}

}  // namespace kp::desk
