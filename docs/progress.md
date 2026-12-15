# Progress checklist

Updated 2026-12-13. `[x]` done, `[~]` partly, `[ ]` not started or unknown. Detail and tests:
[goggles-replacement-plan.md](goggles-replacement-plan.md).

## Totals

| Area | Done | Partly | Left | Items |
|---|---|---|---|---|
| Stages | 1 | 2 | 7 | 10 |
| A. Signal | 2 | 4 | 5 | 11 |
| B. Radio rules | 0 | 4 | 13 | 17 |
| C. Goggles software | 0 | 6 | 7 | 13 |
| D. Phone | 1 | 3 | 4 | 8 |
| **A to D** | **3** | **17** | **29** | **49** |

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
- [~] A2 Reply body: bytes to bits
- [~] A3 Short header: control message to bits
- [ ] A4 Polarity, pilots, anything fixed per session
- [ ] A5 Resend acknowledgements (HARQ)
- [~] A6 Reply timing (5 MHz on PC only)
- [x] A7 Video rates 0, 3, 5, 6
- [ ] A8 Video rates -1, 8, 10
- [~] A9 Widths 10, 20, 40 MHz
- [ ] A10 Signal quality measure
- [ ] A11 Reply format on 10, 20, 40 MHz

## B. Radio rules (port from Open8030)

- [~] B1 Packet layout and checksums
- [ ] B2 Status report
- [ ] B3 Reading the P1's broadcasts
- [ ] B4 Joining
- [ ] B5 Binding
- [ ] B6 Control messages
- [ ] B7 Rate up and down
- [ ] B8 Width 5/10/20/40
- [ ] B9 P1 transmit power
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
- [~] C7 TX power and standby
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
- [ ] D5 Runs without files from your goggles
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
- [ ] Commit both repositories (only when you say so)
