# LAT-001 — Physical optical-loopback acceptance

**Status: NOT RUN — hardware required.**  
**Tracking:** issue #78. This PR is deliberately separate from the software implementation PRs. CI, synthetic replay, emulator tests, and code review do not count as physical acceptance.

## Purpose

Validate the end-to-end optical measurement path on real receiver, decoder, camera, and display hardware. Establish whether the first-changed-row and two-field full-frame metrics are repeatable, and quantify their uncertainty against an independent optical timing reference where available.

This is an optical-loopback measurement, not a direct measurement of decoder-only latency. A HWUI frame-commit timestamp is a software proxy, not a measurement of physical panel scanout.

## Required equipment and configuration record

Record before testing:

- Android device manufacturer/model, Android build, display mode, resolution, and refresh rate.
- Timestamp path actually selected: API 35+ SurfaceControl present-fence signal, or HWUI frame-commit fallback. Record the app's reported source; do not infer it from Android version alone.
- FPV receiver, video standard (PAL/NTSC), decoder/USB interface, camera, lens, and firmware/software versions.
- Camera-to-display geometry, focus, exposure, gain, frame rate, and automatic exposure/focus settings.
- Lighting level and conditions, including reflections, flicker, and ambient-light changes.
- App commit, APK hash, test date, operator, and all relevant app settings.
- Independent reference instrument, probe locations, calibration date/status, bandwidth, and sample rate, if used.

## Test matrix

Run each applicable configuration separately. Never pool data across devices, timestamp sources, video standards, camera/display chains, or materially different display modes.

- [ ] PAL input.
- [ ] NTSC input.
- [ ] API 35+ device using present-fence timestamps.
- [ ] Device using the HWUI commit-proxy fallback (results must remain labelled as proxy measurements).
- [ ] Normal indoor lighting.
- [ ] Low-light conditions.
- [ ] Reflective/glare-prone setup.
- [ ] Different supported aspect ratios and display modes.
- [ ] Picture-in-picture or other overlays, if supported by the intended use case.

Mark unsupported combinations **N/A** and give the reason. Do not silently omit them.

## Procedure

1. Assemble the actual **Android display → FPV camera → analog RF link → receiver/demodulator → decoder/USB interface → Android app** loopback path. Aim the FPV camera at the device display so the displayed test target is visible in the decoded incoming video. Photograph the setup and record the configuration above.
2. Allow the device, camera, and video link to reach a stable operating state. Record any warm-up period and avoid changing exposure, focus, geometry, or lighting during a series.
3. Confirm that guided ROI alignment identifies the intended high-contrast target. Repeat alignment after changing lighting, aspect ratio, display mode, or camera position. Record alignment failures; do not manually substitute an ROI without documenting it.
4. For each configuration, collect **three independent series, each containing at least 20 valid completed measurement runs** (at least 60 valid runs total). Restart the app and re-establish the video source between series. Preserve every run, including failed, aborted, and rejected attempts; report valid and invalid counts separately.
5. Preserve raw/exported diagnostics for every run: sample count, median, MAD, robust spread, agreement, peak margin, first-changed-row result, full-frame result, and timestamp source. Keep the two metrics separate; do not combine their distributions.
6. Exercise lifecycle and source interruption: stop/restart the diagnostic, background/foreground the app, disconnect/reconnect USB, and interrupt/reacquire the video source. Confirm that stale observations are not combined with a new generation, capture stops when requested, and the UI/display returns to its normal state. Record each action and outcome.
7. Where a calibrated photodiode/oscilloscope or equivalent independent optical reference is available, independently time both ends of the optical interval and compare the reference interval with the app's optical-loopback estimate. Record the measurement points, instrument bandwidth, sample rate, calibration, trigger definition, and uncertainty. The reference setup must observe both ends of the interval; measuring only the Android display transition does not independently validate the complete loopback delay. Without a suitable reference, report repeatability only; do not claim absolute glass-to-glass accuracy or physical panel-scanout accuracy.
8. Repeat any failed configuration after correcting the setup. Preserve the original failed evidence and explain the corrective action. Do not overwrite or discard the original failed series.

## Pass/fail criteria

A configuration passes only when all applicable conditions below are demonstrated and the evidence is attached to this PR:

- ROI alignment consistently selects the intended target; ambiguous or low-contrast scenes are rejected rather than silently accepted.
- First-changed-row results are explicitly treated as line-quantized; full-frame results are emitted only from valid adjacent opposite-parity fields.
- Missing fields, sequence gaps, parity mismatches, source restarts, invalid timestamps, and timestamp-source changes invalidate or reject the affected run; no stale or mixed-generation result is reported.
- Three independent series each contain at least 20 valid runs. Failed, aborted, and rejected attempts are counted and explained.
- Median, MAD, robust spread, sample count, agreement, and peak-margin diagnostics are retained and reported for each metric independently and for each series.
- The three series are sufficiently consistent for the stated use case. State the observed spread and justify the acceptance threshold before interpreting results; do not invent a tolerance after seeing the results.
- Lifecycle/source-interruption tests do not leave capture running, retain stale measurements, or leave the diagnostic UI active.
- If absolute latency accuracy is claimed, comparison with an independent calibrated optical reference demonstrates that the error is within a pre-declared tolerance, including reference and timestamp uncertainty. If this condition is not met or no reference is available, limit the conclusion to repeatability and clearly state that absolute accuracy is unverified.
- A proxy timestamp path is never presented as physical panel scanout timing, even if its results are repeatable.

## Evidence required before closing this PR

Attach a completed result table for every tested configuration, raw measurement exports/logs, setup photographs, device/software versions, failures and deviations, and a short conclusion. Include one row per independent series and metric, rather than pooling all samples into one summary.

| Configuration | Series | Metric | Valid runs | Invalid/rejected | Median | MAD | Robust spread | Timestamp source | Reference error/uncertainty |
|---|---:|---|---:|---:|---:|---:|---:|---|---|
| Not tested | — | — | — | — | — | — | — | — | — |

For each matrix item, mark **PASS**, **FAIL**, or **N/A** with a reason. Do not replace “Not tested” with an estimate. Include the raw exports and a mapping from each table row to its corresponding files.

## Merge policy

This PR remains open until the real-world test evidence is attached and reviewed. Merging the implementation PRs does not satisfy this acceptance task. Conversely, this test-only PR does not block compilation of software that is otherwise ready; it blocks claiming LAT-001 hardware acceptance or release readiness for that measurement capability.
