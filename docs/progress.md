# Progress checklist

Updated 2026-12-15. `[x]` done, `[~]` partly, `[ ]` not started or unknown. Detail and tests:
[goggles-replacement-plan.md](goggles-replacement-plan.md).

## Totals

| Area | Done | Partly | Left | Items |
|---|---|---|---|---|
| Stages | 1 | 2 | 7 | 10 |
| A. Signal | 4 | 3 | 4 | 11 |
| B. Radio rules | 1 | 5 | 11 | 17 |
| C. Goggles software | 1 | 5 | 7 | 13 |
| D. Phone | 1 | 4 | 3 | 8 |
| **A to D** | **7** | **17** | **25** | **49** |

## Stages

- [x] 0. Test setup and capture script
- [~] 0b. Recording session: 16 recordings in E:\\fpvos\\s1 (join x2, link lost, idle, chosen data, rates, widths, video at 6 rates). Not recorded: P1 headers, weak signal, goggles menu, goggles power-on
- [ ] 1. Simulated P1
- [ ] 1b. Phone timing check (gate)
- [~] 2. Solve the reply bits: message to reply to radio signal to Wi-Fi frame done and checked offline (native/tests/reply_build.py and reply_wave.py PASS). Left: meaning of 9 free body bits and the 23-bit top control field (rate request); does the P1 accept a built reply -- PARTLY (2026-12-13): the P1 takes real command frames re-synthesised by us (steps 1-4 of reply_ladder.py) but not a changed message; the 9-14 unexplained body bits are what is left. Not a content checksum (22 kinds ruled out).
- [ ] 3. Join and video with no recorded replies
- [ ] 4. Automatic rate, width, power
- [ ] 5. Resends and reconnecting
- [ ] 6. Camera and other controls, binding
- [ ] 7. Top rates, wide channels, Android, range

## A. Signal

- [x] A1 Reply waveform through the adapter (PC)
- [x] A2 Reply body: bytes to bits (5 MHz: the app builds it, in native/fpvos/reply_make.h)
- [x] A3 Short header: control message to bits (power, standby, strategy commands: built by the app, accepted by the air unit live on the phone 2026-12-15)
- [ ] A4 Polarity, pilots, anything fixed per session
- [ ] A5 Resend acknowledgements (HARQ)
- [~] A6 Reply timing (5 MHz on PC only)
- [x] A7 Video rates 0, 3, 5, 6
- [ ] A8 Video rates -1, 8, 10
- [~] A9 Widths 10, 20, 40 MHz (10 MHz receive works)
- [ ] A10 Signal quality measure
- [~] A11 Reply format on 10, 20, 40 MHz: 10 MHz geometry solved offline (NFFT 1024 at 11.2 MS/s, tones +-216, 14 data symbols); its code is not; 20 and 40 not analysed

## B. Radio rules (port from Open8030)

- [~] B1 Packet layout and checksums
- [ ] B2 Status report
- [ ] B3 Reading the P1's broadcasts
- [ ] B4 Joining
- [ ] B5 Binding
- [~] B6 Control messages: power, standby, strategy (video share) built and accepted; width, channel change, camera not known
- [ ] B7 Rate up and down
- [ ] B8 Width 5/10/20/40
- [x] B9 P1 transmit power (built by the app; goes by 100 mW first; live on the phone)
- [ ] B10 Our transmit power and rate
- [~] B11 Channels, search, hopping
- [ ] B12 Resend watchdog and map
- [ ] B13 P1 clock
- [ ] B14 Short frame mode
- [ ] B15 Distance
- [~] B16 Loss detection and reconnect
- [~] B17 Data streams (commands, telemetry, UART)

## C. Goggles software

- [~] C1 Video packet and checks
- [~] C2 Start video, keyframes
- [ ] C3 Settings at link-up
- [ ] C4 Video size and frame rate
- [ ] C5 Channel list and move
- [~] C6 Width and bitrate caps
- [x] C7 TX power and standby (live on the phone, 2026-12-15)
- [ ] C8 Rate policy choice
- [ ] C9 Camera settings
- [ ] C10 Exposure, anti-flicker, strips, camera lock
- [~] C11 Version, info, temperature
- [~] C12 Telemetry and on-screen display (display works)
- [ ] C13 Reset, UART mode, relay

Skipped: air-unit recording, audio, listen-only mode.

## D. Phone

- [~] D1 Adapter on Android, fast start
- [~] D2 Reply timing on Android (faults seen on the S25)
- [x] D3 Decode, display, recording with status line
- [~] D4 Menus
- [~] D5 Runs without files from your goggles: power, standby and strategy commands are built (5 MHz and its 5 MHz-offset variant); still recorded: the joining, login and bind replies, the carrier burst and base reply bits, power 201, the 3 MHz offset, all 10 MHz replies. The recorded files are committed to git for now (private-assets)
- [ ] D6 Range
- [ ] D7 Power draw and heat
- [ ] D8 Decoding the highest rates in real time

## Outside the plan (current app)

- [x] Analog and HDZero screen flicker
- [x] Recording for analog and HDZero
- [ ] Copy `fpvdroid-0.2.1-dvr6.apk` to the phone
- [ ] Test on the phone: fpvOS side bars, status line in recordings, clip shape and quality
- [ ] USB dropouts: cause of the one adapter stall
- [ ] Small points from the code review (PAL/NTSC change during a recording, slight tear in strip mode)
- [ ] Remove the flicker debug logging and frame dumps
- [x] The recorded replies are in git (user's decision 2026-12-15, to be replaced); PR 8 and 1 merged on the fork; PR 11 open (more commands)
- [ ] Live analog and HDZero test of the merged main
- [ ] 10 MHz: learn the reply code (needs about 5000 clean replies: one P1 + goggles capture of 30 s) and read the width-ask frames 900/901 of join10s.bin
- [ ] Per-install identity, joining/login/bind replies built by the app, an own carrier burst (see E:\\fpvos\\p1-data-plan-2026-12-15.md)


## 2026-12-15 night
- Width command read from the goggles' own replies: command 0x24, value 4 = 10 MHz, 5 = 20 MHz (0 sent when joining). The builder can make it (`width4`, `width5`); the app does not send it yet.
- Power 201 is the plain power command (the recorded file had bad bits); built like the others.
- The 10 MHz reply is the same 216-tone format as 5 MHz (RF 5839.07 MHz), readable with the 5 MHz tools; no command in the 60 s capture.
- fpvOS page: Link width offers 5, 10 and 20 MHz (20 only as a setting for now); segmented controls size to their labels.
