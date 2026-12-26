// fpvDROID desktop: a newer release looked for. See update_check.h.
#include "update_check.h"

#include <algorithm>
#include <memory>
#include <string_view>
#include <utility>

namespace kp::desk {

System this_system() {
#if defined(_WIN32)
  return System::Windows;
#elif defined(__APPLE__)
  return System::Mac;
#else
  return System::Linux;
#endif
}

bool has_file_for(const Release &r, System s) {
  return std::any_of(r.files.begin(), r.files.end(), [&](std::string name) {
    for (char &c : name)
      if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    const auto has = [&](std::string_view word) { return name.find(word) != std::string::npos; };
    const auto ends = [&](std::string_view end) { return name.ends_with(end); };
    switch (s) {
      case System::Windows: return has("windows") || ends(".exe") || ends(".msi");
      case System::Linux: return has("linux") || ends(".appimage") || ends(".deb") || ends(".rpm");
      case System::Mac: return has("macos") || ends(".dmg");
    }
    return false;
  });
}

UpdateCheck::UpdateCheck(Engine &engine, SettingsStore &settings, const SystemPorts &system, Worker &worker, Build build)
    : _engine(engine), _settings(settings), _system(system), _worker(worker), _build(std::move(build)) {}

void UpdateCheck::start() {
  if (_build.release) _at = _system.now_ms() + kAfterMs;
}

void UpdateCheck::turn() {
  if (!_at || _system.now_ms() < *_at) return;
  _at.reset();
  const auto answer = std::make_shared<std::string>();
  _worker.run("update check", [answer, get = _system.https_get] { *answer = get(kLatestRelease, kTimeoutMs); },
              [this, answer] {
                const auto latest = release_of(*answer);
                if (!latest) return _engine.log("update: no answer");
                const bool here = has_file_for(*latest, this_system());
                _engine.log("update: the latest release is " + latest->version +
                            (here ? "" : ", with nothing for this system"));
                if (here) _version = update_to_tell(*answer, _build.version, _settings.get().update_skipped);
              });
}

void UpdateCheck::open(std::function<void()> failed) {
  if (_version.empty()) return;
  const auto opened = std::make_shared<bool>(false);
  _worker.run("release page",
              [opened, page = Release{std::exchange(_version, ""), {}}.page(), open = _system.open_url] {
                *opened = open(page);
              },
              [opened, failed = std::move(failed)] {
                if (!*opened) failed();
              });
}

void UpdateCheck::skip() {
  if (_version.empty()) return;
  _settings.update([&](Settings &s) { s.update_skipped = _version; });
  _version.clear();
}

}  // namespace kp::desk
