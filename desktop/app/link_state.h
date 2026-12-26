// fpvDROID desktop: how the adapter stands, as the link that looks after it (link.h) says it and the status line puts
// it into words (status_words.h). The Android app's UsbLink.State, with Setup in place of Android's asking for
// permission.
#pragma once
#include <optional>
#include <string>

#include "state.h"

namespace kp::desk {

enum class LinkState {
  NoAdapter,  // nothing plugged in (or not the one chosen: `message` says so)
  Setup,      // it is there, and this app may not open it: LinkStatus::setup says what is missing
  Switching,  // it is coming back to the bus as a USB 3 device
  Opening,    // chip bring-up (seconds)
  Reopening,  // the same, at once, because the USB data path wedged or the adapter stopped answering while still
              // plugged in: a gap that mends itself, no trouble unless it ends anywhere but in Running
  Running,    // on USB 3, or on USB 2 where that is all there is
  Waiting,    // something failed; it is tried again shortly
  Failed,     // something failed that trying again by itself will not mend
};

struct LinkStatus {
  LinkState state = LinkState::NoAdapter;
  // What happened, and what to do if anything: a short sentence for the status line; "": the usual one.
  std::string message;
  // What went wrong in the radio's own terms (a libusb error, a chip bring-up step), for the Signal tab and a bug
  // report, never on the status line. "": nothing more to say than `message`.
  std::string cause;
  SetupNeeded setup = SetupNeeded::None;  // Setup: what for
  bool setting_up = false;                // ... and it is being done
  bool usb2 = false;                      // Running: on a USB 2 link
  bool in_use = false;                    // Waiting: another program has the adapter (`message` says which, if known)
  // Waiting, for all that an adapter goes through that keeps dropping off USB: what it is at just now (NoAdapter: off the
  // bus). None: nothing but `state`.
  std::optional<LinkState> meanwhile = std::nullopt;
  LinkState at() const { return meanwhile.value_or(state); }
  bool operator==(const LinkStatus &) const = default;
};

}  // namespace kp::desk
