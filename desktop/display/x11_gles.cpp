// fpvDROID desktop, Linux: see x11_gles.h.
#include "x11_gles.h"

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/Xrandr.h>

#include <mutex>

namespace kp::desk {

namespace {

// Xlib's own handler ends the process: an error on our connection (the window went while it was asked about) must not.
// There is one handler for all connections: the others' errors go on to the one before.
Display *g_ours = nullptr;
XErrorHandler g_before = nullptr;
int on_error(Display *d, XErrorEvent *e) { return d == g_ours || !g_before ? 0 : g_before(d, e); }

double mode_hz(const XRRModeInfo &m) {
  double lines = m.vTotal;
  if (m.modeFlags & RR_DoubleScan) lines *= 2;
  if (m.modeFlags & RR_Interlace) lines /= 2;
  return m.hTotal && lines > 0 ? static_cast<double>(m.dotClock) / (m.hTotal * lines) : 0;
}

}  // namespace

bool X11Side::open(void *toolkit, unsigned long window, std::string &why) {
  static std::once_flag once;
  std::call_once(once, [toolkit] {
    XInitThreads();
    g_ours = XOpenDisplay(toolkit ? DisplayString(static_cast<Display *>(toolkit)) : nullptr);
    if (g_ours) g_before = XSetErrorHandler(on_error);
  });
  Display *d = g_ours;
  if (!d) return why = "no connection to the X server", false;
  _display = d;
  _window = window;
  XWindowAttributes a{};
  if (!XGetWindowAttributes(d, window, &a)) return why = "the X server knows no such window", false;
  _visual = XVisualIDFromVisual(a.visual);
  const std::string name = "_NET_WM_CM_S" + std::to_string(XScreenNumberOfScreen(a.screen));
  _compositor = XInternAtom(d, name.c_str(), False);
  int event, error, major = 0, minor = 0;
  _randr = XRRQueryExtension(d, &event, &error) && XRRQueryVersion(d, &major, &minor) && (major > 1 || minor >= 3);
  _looked = 0;
  return true;
}

void X11Side::look(double now) {
  if (!_display || (_looked > 0 && now - _looked < 1)) return;
  _looked = now;
  Display *d = static_cast<Display *>(_display);
  XWindowAttributes a{};
  int x = 0, y = 0;
  Window child;
  if (!XGetWindowAttributes(d, _window, &a) || !XTranslateCoordinates(d, _window, a.root, 0, 0, &x, &y, &child)) return;
  bool covers = false;
  // the monitor that has the window's middle
  if (XRRScreenResources *r = _randr ? XRRGetScreenResourcesCurrent(d, a.root) : nullptr) {
    const int mx = x + a.width / 2, my = y + a.height / 2;
    for (int i = 0; i < r->ncrtc; i++) {
      XRRCrtcInfo *c = XRRGetCrtcInfo(d, r, r->crtcs[i]);
      if (!c) continue;
      const int right = c->x + static_cast<int>(c->width), bottom = c->y + static_cast<int>(c->height);
      if (c->mode && mx >= c->x && mx < right && my >= c->y && my < bottom) {
        for (int m = 0; m < r->nmode; m++)
          if (r->modes[m].id == c->mode) _hz = static_cast<float>(mode_hz(r->modes[m]));
        covers = x <= c->x && y <= c->y && x + a.width >= right && y + a.height >= bottom;
      }
      XRRFreeCrtcInfo(c);
    }
    XRRFreeScreenResources(r);
  }
  _way = XGetSelectionOwner(d, _compositor) == 0 ? Way::Direct : covers ? Way::Unknown : Way::Composited;
}

}  // namespace kp::desk
