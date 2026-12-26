// fpvDROID desktop: a newer release looked for, once in a run of the app, some seconds after its start, and told of
// where it has something for this system to download. The Android app's UpdatePopup.kt, less the pop-up; what GitHub's
// answer says is versions.h's to read.
#pragma once
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

#include "engine.h"
#include "ports.h"
#include "settings.h"
#include "versions.h"

namespace kp::desk {

// What this build is, as versions.h has it; a test's is what it likes.
struct Build {
  bool release = release_build();
  std::string version = app_version();
};

// Whether one of the files is for this system, by its name: it says so, as those of scripts/build-desktop-app.sh do
// ("fpvdroid-windows-x64.zip"), or ends as that system's packages do (.exe, .msi; .AppImage, .deb, .rpm; .dmg).
enum class System { Windows, Linux, Mac };
System this_system();
bool has_file_for(const Release &r, System s);

class UpdateCheck {
public:
  static constexpr int64_t kAfterMs = 5000;  // the adapter and the picture come first
  static constexpr int kTimeoutMs = 10'000;

  UpdateCheck(Engine &engine, SettingsStore &settings, const SystemPorts &system, Worker &worker, Build build);
  void start();  // the app has begun
  void turn();
  const std::string &version() const { return _version; }  // of the release to tell of; "": none
  // Its page in the browser. failed: no browser would open it. Told of no more in this run either way.
  void open(std::function<void()> failed);
  void skip();  // ... nor ever again

private:
  Engine &_engine;
  SettingsStore &_settings;
  const SystemPorts &_system;
  Worker &_worker;
  const Build _build;
  std::optional<int64_t> _at;
  std::string _version;
};

}  // namespace kp::desk
