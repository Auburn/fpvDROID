// fpvDROID desktop: is there a newer release? What GitHub says of the project's latest one, read here; asking it
// (platform.h https_get) and telling the user are others'. The Android app's Release (UpdatePopup.kt).
#pragma once
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace kp::desk {

// This build: its version ("1.2.2"), the Android app's (versionName in android/app/build.gradle.kts, read by
// CMakeLists.txt); the commit it is of ("3ecd7f41", "": not known); and whether it is one of the project's releases, the
// only builds that look for a newer one (cmake -DFPVDROID_RELEASE=ON).
std::string app_version();
std::string app_commit();
bool release_build();

// The project's releases as a user would type it, and where GitHub answers which is the latest: never a draft or a
// pre-release (so not the rolling main build).
inline constexpr const char *kReleases = "github.com/Auburn/fpvDROID/releases";
inline constexpr const char *kLatestRelease = "https://api.github.com/repos/Auburn/fpvDROID/releases/latest";

struct Release {
  std::string version;             // "1.3.0"
  std::vector<std::string> files;  // the names of what can be downloaded: whether there is one for this system
  std::string page() const { return std::string("https://") + kReleases + "/tag/v" + version; }
};

// The release that answer is of; none: it is no release, is a draft or a pre-release, or its tag is no version
// (vX.Y.Z).
std::optional<Release> release_of(const std::string &json);

// a is a later version than b. One that is no version (a build of its own, "": none) is older than any.
bool newer(std::string_view a, std::string_view b);

// The version to tell the user of, or "": none that is newer than `current` (this build's) and `skipped` (the newest
// one not to be told of again).
std::string update_to_tell(const std::string &json, std::string_view current, std::string_view skipped);

}  // namespace kp::desk
