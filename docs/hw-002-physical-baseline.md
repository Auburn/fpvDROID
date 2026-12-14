# HW-002 physical single-receiver latency baseline

**Status: NOT RUN — target hardware measurements are outstanding.**

This is the separate hardware-evidence record for issue #3. The source-backed pipeline map and measurement protocol are already in [002-video-path-latency.md](../agents/chatgpt-orchestrator/results/002-video-path-latency.md). This document is the run sheet for the actual baseline; it does not claim that a measurement has been performed.

## Test configuration

Record before each run:

- App commit SHA, APK/build identifier and app settings.
- Android device model, Android version/API level, kernel/build and thermal state.
- RTL8812BU adapter manufacturer/board revision, USB VID:PID, USB port/OTG path and negotiated USB link speed.
- Antenna model, connector/cable, placement and orientation.
- Camera, VTX, RF channel, transmitter power and analog video standard (PAL/NTSC).
- Display model, resolution, refresh rate and presentation mode (compositor/front-buffer, where available).
- Sample rate, comb, smooth-lines, strips, Vsync and all other receiver settings.
- Ambient temperature, device temperature, power source and background workload.

## Required measurements

### Internal pipeline timing

Use the existing instrumentation protocol to distinguish:

- Source/sample timestamp.
- Bank callback arrival and bank-queue residence.
- DSP and decode service times.
- Decode-queue residence and drops.
- Row-completion time versus completed-line callback arrival.
- Screen handoff, render take, texture upload and swap.
- EGL display-present timestamp where available; identify estimated compositor timing separately.

For each stage and queue, report p50, p95, p99 and maximum, plus queue high-water marks, drops, decoder lock/reacquisition, CPU and memory. Do not equate service time with end-to-end age.

### Optical glass-to-screen measurement

- Use the same camera/VTX/receiver/display chain throughout each comparison.
- Drive a fast LED in the camera view with a repeatable coded or pseudorandom sequence.
- Record the physical LED and receiver display in the same high-speed-camera shot.
- Use at least 240 fps to reproduce the historical method; prefer 480/960 fps or global shutter when available.
- Measure first visible changed pixel and 50%-changed display ROI separately using image differencing.
- Collect at least 100 transitions per configuration across multiple runs.
- Report median, p95, p99, range, sample count and uncertainty from camera frame interval, exposure, rolling shutter, LED response and display scanout.
- Run the default single-receiver configuration first. Change one variable at a time for later comparisons.

The historical README values (13 ms first change / 22 ms half-picture) are reference claims only; they are not the current measured baseline.

## Run record

| Field | Result |
|---|---|
| Run ID / date | NOT RUN |
| App commit / build | — |
| Device / Android | — |
| Adapter / USB path / link speed | — |
| Camera / VTX / RF channel | — |
| Video standard | — |
| Display / refresh / presentation mode | — |
| Receiver settings | — |
| Thermal / ambient conditions | — |
| Transition count | — |
| First-change median / p95 / p99 | — |
| 50%-changed median / p95 / p99 | — |
| Internal stage and queue percentiles | — |
| Dropped banks/blocks / decoder losses | — |
| Measurement uncertainty | — |
| Raw logs / recordings / analysis | — |
| Deviations / failed attempts | — |

## Acceptance and reporting

- Attach the raw high-speed recording, event extraction/analysis, internal timing logs and the completed configuration record.
- Retain failed/rejected transitions and explain exclusions; do not report only successful samples.
- Keep first-change and 50%-changed metrics separate.
- Keep capture-to-screen, capture-to-present and optical camera-to-display scope distinct.
- Do not claim a performance improvement without a same-hardware, same-settings before/after comparison.
- Do not close issue #3 or mark this PR complete until a real target-hardware run and its uncertainty analysis have been reviewed.

**Current result: NOT RUN.** No new latency baseline or performance improvement is claimed.
