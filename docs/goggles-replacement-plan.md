# Plan: the app replaces the fpvOS goggles (Wi-Fi adapter + phone)

Draft, 2026-12-13. Status words: **done** (works), **partly**, **open** (not started), **unknown** (needs study).

## Other projects we can use

| Project | What it gives us | Limits |
|---|---|---|
| [mh1412/Artosyn-Reverse-Engineering](https://github.com/mh1412/Artosyn-Reverse-Engineering) | Raw radio samples to video at 20 MHz, rates 8 and 10: exact bit order, error-correction tables (WiMAX LDPC), block checksum 0x1021, fixed XOR mask. Firmware and register notes. P1 Air device study | Downlink only; header bytes not decoded; the tables carry no licence, so study only until that is settled |
| [gehee/fpvOS](https://github.com/gehee/fpvOS) | The software on our P1 and goggles: the pinned radio firmware (gehee/Open8030 `82d8018`), the P1 transport patch, the rate table and its thresholds | GPL-3.0; our units may run an older release |
| [v0l/waveshark](https://github.com/v0l/waveshark) | A second, independent decoder of the same signal family | Not yet studied |
| [gehee/ar_libre](https://github.com/gehee/ar_libre), [henkwiedig/ar8030-transport](https://github.com/henkwiedig/ar8030-transport) | How a host talks to the radio and carries video | Host side only |

Use fpvOS's pinned Open8030, not mh1412's newer one, for the port and the simulated P1.

First ideas to try on our reply bits (A2, A3), taken from the downlink work: the same LDPC family, a CRC16 (0x1021)
per group and a fixed XOR mask. This is a hypothesis; our replies may be coded differently.

## One recording session, everything at once

Hardware is used once, after the capture script is written and rehearsed. Each segment is checked on the spot, so a
bad one is redone while the units are still on. Saved for each: raw samples of both directions, the bytes the goggles
delivered, and what the P1 decoded from our replies (the ground truth for A2 and A3).

| # | Segment | Feeds |
|---|---|---|
| 1 | Read-only: versions of fpvOS and radio firmware on both units, radio configuration | everything |
| 2 | Join from cold, three times (P1 and goggles power cycled) | B3, B4, A4 |
| 3 | Chosen data up: patterns that vary every reply bit, read back on the P1 | A2 |
| 4 | Every control message the goggles can send: each rate, width, channel, power, frame mode | A3, B6-B10, B14 |
| 5 | Every video rate and width, with the delivered video | A7-A9, C1 |
| 6 | Weak signal: rate falling, blocks lost and resent | A5, A10, B7, B12 |
| 7 | Link lost and regained, both directions | B16 |
| 8 | Channel and TX power changed in the goggles' menu and put back (camera and other commands need no recording: kestrel's source gives their bytes) | B11, B17, C5, C7 |
| 9 | Idle 2 minutes: the periodic messages | B2, B11, B13 |

- Needs: P1 with a fan, goggles on USB in bridge mode, adapter in the PC, about 45 minutes, and help moving units.
- Approval needed first for: switching the goggles' mode, temporary radio settings, reading the P1 while it runs.
- Binding is left out: it writes the P1's pairing file, which needs separate approval.
- **All recordings go to `E:\fpvos\`** (this and every later one), one folder per session. It is an NVMe drive; D: and
  C: are nearly full. Recordings are never put in git. The earlier ones were moved to `E:\fpvos\re-captures` on
  2026-12-13; `build\re-captures` is now a link to it, so the old scripts still work.
- Raw samples are large (about 80 MB a second per antenna at 20 MS/s, two antennas), so segments are kept short and
  free space is checked first.
- 40 MHz may not record cleanly; if it does not, that stays an open item.

After this, stages 0 to 2 and most of 3 run on the PC alone. Live hardware is still needed to prove each stage.

## Review: can this plan fail? (2026-12-13)

It is not guaranteed. Gates, in order; a failed gate means stopping to choose again, not pressing on.

| Gate | Question | If it fails |
|---|---|---|
| G1, stage 1b | Can the phone send replies on time and keep receiving for 10 minutes? | Fix the timing first; the rest is no use on a phone without it |
| G2, stage 2 | Can a reply be built from chosen bytes, header included? | New recordings; if that fails too, only replayed replies are possible |
| G3, stage 3 | Does the P1 accept built replies and send video, goggles off? | Compare on air with the goggles' replies |
| G4, stage 5 | Can lost blocks be asked for again (A5)? | Live with losses: less reliable than the goggles |
| G5, stage 7 | Range and high rates close enough to the goggles? | The adapter is the limit; software cannot fix it |

What the check found:

- **Phone timing was left to stage 7 and marked unknown.** It is known to be hard: the adapter-only mode ran on the
  S25 on 2026-12-11 and needed many fixes (replies up to 11 ms late, a junk timer register). Moved up to stage 1b.
- **Wide links are a different reply.** The replies we read and send come from 5 MHz links. The 10 and 20 MHz
  recordings show none of that shape, so their reply format is unstudied (new item A11).
- **The simulated P1 is thinner than described.** Open8030's `ap.c` does join, status report and port-0 commands. It
  does not act on rate requests, resends or video; those live in the chip-facing code and must be written for the
  test. A pass at level 3 is weaker than a pass on air.
- **The reply rule does not carry over fully.** Learned on one recording and scored on another from minutes later:
  header 86.7% of replies exact, body 96.7%. The misses are unexplained (other message kinds, or something that
  changes per session). Nothing yet tests it across days, links or another unit.
- **Phone computing power for high rates is unmeasured** (new item D8). At 5 MHz the decoder took 0.6 of a PC core.
- **Legal and radio limits:** the reply is shaped inside a 20 MHz Wi-Fi frame, so it uses more spectrum and likely
  has less range than the goggles. Neither range nor the emission has been measured.
- **Two bugs in the session script, fixed:** a rate ceiling of -1 would have removed the ceiling; the versions step
  was in the plan but not in the script. The versions step and the P1 header reader are still untried on hardware.

## Stage 0: done on 2026-12-13

- `python native/tests/open8030.py`: 27 of 27 Open8030 suites pass at fpvOS's pinned version (T1).
- `build/re-venv/Scripts/python native/tests/reply_code.py`: the signal test with fixed held-back replies (T2).
  Today: header exact on 99.9% of held-back replies, body 99.1%, replies of unknown kind 85.3%. It does not yet build
  a reply from message bytes.
- `native/tools/capture_session.py`: the recording session, 19 segments, 445 s, 71 GB into `E:\fpvos`. Rehearsed
  offline: commands printed, checker run on old recordings. Not yet run on hardware, including the P1 header reader
  with the camera app running.

## Done means

With the goggles off, the phone and adapter join the P1, show smooth video, change rate, width, channel and power
as the signal changes, recover lost blocks and dropped links, control the camera, record, and bind a new P1.
No recorded replies anywhere: the app builds every byte.

## What runs on each side

| Layer | On the goggles | On the P1 | In our app |
|---|---|---|---|
| Application | kestrel-gnd (open source) | kestrel-air (open source) | port what the ground needs |
| Radio rules | Open8030, receiver role (MIT) | Open8030, air role, plus fpvOS patches | port the receiver role |
| Radio signal | AR8030 chip hardware | AR8030 chip hardware | reverse engineer |

Sources: github.com/mh1412/Open8030, github.com/gehee/kestrel-gnd, github.com/gehee/kestrel-air.
The public Open8030 may not match the build on this P1 (its P1 transport patch is not in that repository).

## How it is tested

| Level | Checks | Against | Hardware |
|---|---|---|---|
| T1 parts | each message built and read | Open8030's own tests and code, byte for byte | none |
| T2 signal | bytes to radio bits and back | recorded goggles replies, part held back and never used to fit | none |
| T3 link | join, video, rate, resends, drops | a simulated P1 built from Open8030's air-role code | none |
| T4 air | timing and the real P1 | a scripted run that prints pass or fail | P1 + adapter |

Two completeness rules:
- Every reply the real goggles sent in the recordings must be explained and rebuilt. Anything left over is a
  missing item in this list.
- No item is finished until its test passes. A skipped item needs a written reason.

## Inventory

### A. Signal (the chip's job)

| # | Item | State | Test |
|---|---|---|---|
| A1 | Reply waveform, 20 MHz frame shaped by the adapter | done on PC | T4 |
| A2 | Reply body: bytes to bits (800 data bits placed, check bits mostly linear) | partly | T2 |
| A3 | Short header: the 7-byte control message to bits (about 44 free bits) | partly | T2 |
| A4 | Burst polarity, pilots, anything left fixed per session | unknown | T2 |
| A5 | Resend requests: the chip's own block acknowledgements (HARQ) in the reply | unknown | T2, T4 with weak signal |
| A6 | Reply timing locked to the P1's frame, including 40 MHz and the short frame | partly (5 MHz, PC) | T4 |
| A7 | Video rates 0, 3, 5, 6 | done | T2 |
| A8 | Video rates -1, 8, 10 and above (167 bits never sent at 8) | open | T2, T4 |
| A9 | Widths 10, 20, 40 MHz (10 MHz seen working only with the goggles' radio) | partly | T2, T4 |
| A10 | Signal quality measure (SNR, block errors) for the rate and width rules | open | T2 |
| A11 | Reply format on 10, 20 and 40 MHz links | unknown | T2, T4 |

### B. Radio rules (port of Open8030's receiver role)

| # | Item | Open8030 source | State | Test |
|---|---|---|---|---|
| B1 | Packet layout, checksums | mac.c, frame.c | partly (reading) | T1 |
| B2 | Status report, 16 bytes | dev_tx.c | open | T1, T2 |
| B3 | Read the P1's broadcasts (full and short form) | mac.c | open | T1, T3 |
| B4 | Join: admission, login, acknowledgement | dev.c | open | T1, T3 |
| B5 | Binding a new P1 | binding.c | open | T3, T4 |
| B6 | 7-byte control messages: send, repeat, count down, receive | phy_control.c, phy_receive.c | open | T1, T3 |
| B7 | Rate up and down | dev_mcs.c | open | T1, T3, T4 |
| B8 | Width 5/10/20/40 | dev_width.c, rf_device.c | open | T1, T3, T4 |
| B9 | P1 transmit power, automatic | pwr_auto.c | open | T1, T3, T4 |
| B10 | Our own transmit power and its rate and command handling | tx_mcs.c, power*.c | open | T3, T4 |
| B11 | Channel list, search, scan, hopping | channel_*.c, scan*.c | partly (manual, find) | T3, T4 |
| B12 | Resend watchdog and the P1's resend map | dev.c, frame_stamp.c | open | T1, T3, T4 |
| B13 | Frame stamps and P1 clock (latency figure) | ap_time.c, frame_stamp.c | open | T1, T3 |
| B14 | Short frame mode | rf_device.c | open | T3, T4 |
| B15 | Distance estimate | rf_device.c | open | T1, T4 |
| B16 | Loss detection and reconnect | fch_monitor.c, rf_device.c | partly | T3, T4 |
| B17 | Data streams on the link (commands, telemetry, UART/RC bridge) | dev.c, data_framing.c | partly (telemetry read) | T1, T3 |

### C. Ground application (from kestrel-gnd / kestrel-air)

| # | Item | Command | State in app | Test |
|---|---|---|---|---|
| C1 | Video packet: header, checksums, slices, strips, picture number | kestrel_air.h | partly | T1, T3 |
| C2 | Start video, ask for keyframes | 0x28, 0x20 | partly (goggles-radio mode) | T3, T4 |
| C3 | Settings handshake at link-up, settings re-sent when the air app restarts | 0x10 | open | T3, T4 |
| C4 | Video size and frame rate | 0x08 | open | T3, T4 |
| C5 | Channel list and channel move | 0x29, 0x21, 0x2c | open in adapter mode | T3, T4 |
| C6 | Width, width cap, bitrate cap | 0x24, 0x41, 0x40, 0x26 | partly (goggles-radio mode) | T3, T4 |
| C7 | TX power and standby | 0x22, 0x23 | partly (goggles-radio mode) | T3, T4 |
| C8 | Rate policy choice | 0x25 | open | T3, T4 |
| C9 | Camera: scene, EV, saturation, sharpness, white balance, rotate, focus, noise, contrast | 0x01-0x06, 0x0e, 0x1b, 0x1c, 0x27 | open | T3, T4 |
| C10 | Max exposure, anti-flicker, strips, camera lock | 0x43, 0x45, 0x44, 0x46 | open | T3, T4 |
| C11 | Version and info messages, temperature, reports from the P1 | air to ground | partly | T1, T3 |
| C12 | Flight-controller telemetry and on-screen display (MSP) | link port 3 | done (display), rest open | T1, T4 |
| C13 | Reset settings, UART mode, relay | 0x1e, 0x2a, 0x2d | open; reset asks first | T3 |
| C14 | Recording on the air unit's card | 0x08-0x0c | skip: kestrel-air does not implement it | - |
| C15 | Audio | 0x2b | skip: the P1 has none | - |
| C16 | Spectator (listen-only) mode | Open8030 | skip: we are the only receiver | - |

### D. Phone app

| # | Item | State | Test |
|---|---|---|---|
| D1 | Adapter over USB on Android, fast start (about 125 s on the PC with our firmware change) | partly | T4 |
| D2 | Reply timing held on Android | partly (ran on the S25, timing faults) | T4 |
| D3 | Hardware decode, display, recording with status line | done | existing |
| D4 | Menus for channel, width, power, rate, camera, bind | partly | app tests |
| D5 | Runs without files copied from the user's goggles (identity, calibration, firmware) | open | T3, T4 |
| D6 | Range and weak signal against the real goggles | unknown | T4 field test |
| D7 | Power draw and heat on the phone | unknown | T4 |
| D8 | The phone decodes the highest rates in real time | unknown | T4 |

## Order of work

| Stage | Work | Passes when | P1 needed |
|---|---|---|---|
| 0 | Test setup: T1 (Open8030 tests building here), recordings sorted into fit and held-back sets; capture script written and rehearsed | tests run with one command | no |
| 0b | The one recording session above | every segment passes its check | yes, once |
| 1 | Simulated P1 (T3): `ap.c` plus the rate, width and resend behaviour it lacks | a reference receiver joins it, sees rate requests honoured | no |
| 1b | Phone timing: replies on time while receiving, on the S25 | `native/tools/phone_timing.py` passes on a 10 minute log | yes, P1 |
| 2 | Signal: A2, A3, A4 | predicts held-back replies bit for bit | no |
| 3 | Join and video: B1-B6, C1-C3, A6 | T3 passes, then video on air with no recorded replies | stage end |
| 4 | Adapting: A10, B7-B10, C6-C8 | rate, width and power follow a fading signal | stage end |
| 5 | Reliability: A5, B12, B13, B16 | lost blocks resent, link back after a drop | yes, weak signal |
| 6 | Controls: B5, B11, B14, B15, C4, C5, C9-C13, D4 | each command takes effect on the P1 | stage end |
| 7 | Speed and range: A7-A9, D1, D2, D5-D7 | top rates and widths on the phone, field test | yes |

## Risks

1. **A2/A3 may not be solvable from the recordings.** Fallback: new recordings with chosen data, using the goggles.
   Nothing else proceeds without it, so it is stage 2.
2. **A5 is chip behaviour that no source documents.** Without it, lost video blocks stay lost.
3. **The adapter is not the goggles' radio.** Range, top rates and timing may end up below the goggles.
4. **fpvOS changes on this P1** may add behaviour the public code lacks.
5. **Calibration and identity** come from the user's own unit and stay out of git.

## Rules

- Nothing is flashed or written on the goggles. The P1 gets RAM-only changes, each approved.
- Ported code keeps its licence notices (Open8030: MIT; check kestrel's licence before copying code).
- Recordings and replies stay on this PC.
