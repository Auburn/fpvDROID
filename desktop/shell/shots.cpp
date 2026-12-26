#include "shots.h"

#include <algorithm>
#include <mutex>
#include <utility>
#include <vector>

#include "log.h"
#include "ui/png.h"

namespace kp::desk {

struct Shots::Wish {
  std::mutex m;
  std::string file;
};

namespace {

// An image kept up to date from what the Display is given of it
struct Kept {
  std::vector<uint8_t> px;
  int width = 0, height = 0;
  Pixels ref() const { return {px.empty() ? nullptr : px.data(), width, height}; }
  void take(const uint8_t *from, int w, int h, size_t stride, RectI r) {
    if (w != width || h != height) {
      *this = {std::vector<uint8_t>(size_t(w) * h * 4), w, h};
      r = {0, 0, w, h};
    }
    r = r.cut({0, 0, w, h});
    for (int y = r.y0; y < r.y1; y++)
      std::copy_n(from + size_t(y) * stride + size_t(r.x0) * 4, size_t(r.width()) * 4,
                  &px[(size_t(y) * w + r.x0) * 4]);
  }
};

class Keeping final : public Display {
public:
  template <class Wish>
  Keeping(std::unique_ptr<Display> real, Wish wish)
      : _d(std::move(real)), _wanted([wish] {
          const std::lock_guard l(wish->m);
          return std::exchange(wish->file, {});
        }) {}

  const char *name() const override { return _d->name(); }
  bool resize(int width, int height) override { return _d->resize(width, height); }
  void set_vsync(bool on) override { _d->set_vsync(on); }
  bool wait_room(int timeout_ms) override { return _d->wait_room(timeout_ms); }
  double due(double now) override { return _d->due(now); }
  void picture(const uint8_t *rgbx, int width, int height, int y0, int y1) override {
    _picture.take(rgbx, width, height, size_t(width) * 4, {0, y0, width, y1});
    _d->picture(rgbx, width, height, y0, y1);
  }
  void layer(std::shared_ptr<const PictureLayer> l) override {
    _layer = l;
    _d->layer(std::move(l));
  }
  void card(const uint8_t *rgbx, int width, int height) override {
    _card.take(rgbx, width, height, size_t(width) * 4, {0, 0, width, height});
    _d->card(rgbx, width, height);
  }
  void ui(const uint8_t *rgba, int width, int height, size_t stride, const RectI *changed, int n) override {
    if (n < 0) _ui.take(rgba, width, height, stride, {0, 0, width, height});
    for (int i = 0; i < n; i++) _ui.take(rgba, width, height, stride, changed[i]);
    _d->ui(rgba, width, height, stride, changed, n);
  }
  Presented present(const Composition &c, const RectI *changed, int n) override {
    const Presented p = _d->present(c, changed, n);
    if (p.result == Presented::Result::Ok)
      if (const std::string file = _wanted(); !file.empty()) write(file, c);
    return p;
  }
  int64_t shown_at(uint64_t id) override { return _d->shown_at(id); }
  bool gives_shown_times() const override { return _d->gives_shown_times(); }
  float refresh_hz() override { return _d->refresh_hz(); }
  Path path() override { return _d->path(); }
  bool read_back(std::vector<uint8_t> &rgbx, int &width, int &height) override {
    return _d->read_back(rgbx, width, height);
  }

private:
  void write(const std::string &file, const Composition &c) {
    std::vector<uint8_t> px;
    int width = c.width, height = c.height;
    const bool read = _d->read_back(px, width, height);
    if (!read) {
      Kept layer;
      if (_layer) {
        layer = {std::vector<uint8_t>(size_t(_layer->width) * _layer->height * 4), _layer->width, _layer->height};
        uint64_t seen = 0;
        _layer->changes(seen, [&](int lo, int hi, const uint8_t *from) {
          std::copy_n(from, size_t(hi - lo) * layer.width * 4, &layer.px[size_t(lo) * layer.width * 4]);
        });
      }
      width = c.width, height = c.height;
      compose_reference(c, _picture.ref(), layer.ref(), _card.ref(), _ui.ref(), px);
    }
    const bool ok = write_png(file, px.data(), width, height, size_t(width) * 4, 3);
    KP_LOGI("app: %s %s, %d x %d, %s", ok ? "wrote" : "could not write", file.c_str(), width, height,
            read ? "read back" : "worked out");
  }

  std::unique_ptr<Display> _d;
  std::function<std::string()> _wanted;
  Kept _picture, _card, _ui;
  std::shared_ptr<const PictureLayer> _layer;
};

}  // namespace

Shots::Shots() : _wish(std::make_shared<Wish>()) {}
Shots::~Shots() = default;

Screen::Factory Shots::factory() {
  return [wish = _wish](const NativeWindow &w, int width, int height, bool vsync, std::string &why)
             -> std::unique_ptr<Display> {
    auto d = make_display(w, width, height, vsync, why);
    if (!d) return nullptr;
    return std::make_unique<Keeping>(std::move(d), wish);
  };
}

void Shots::take(const std::string &file) {
  const std::lock_guard l(_wish->m);
  _wish->file = file;
}

}  // namespace kp::desk
