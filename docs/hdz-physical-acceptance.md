# HDZero physical RTL8812BU acceptance protocol

**Status: NOT RUN — target hardware evidence required.** This is the live-device acceptance record for the HDZero decoder, gain-control, bad-block hiding, OSD and display-path changes exposed by integration PR #121. CI, synthetic IQ fixtures, saved recordings and desktop replay do not substitute for a live RTL8812BU/HDZero test.

This protocol is an acceptance gate, not a claim that hardware has been tested. Mark each test PASS, FAIL or NOT RUN and attach its evidence. Missing instrumentation or unavailable hardware is NOT RUN, never PASS.

## 1. Scope and prerequisites

Test the exact integration commit proposed for acceptance, not an unspecified local build. The minimum target is one Android host, one RTL8812BU adapter and one live HDZero VTX/camera path. Results apply only to the recorded hardware/firmware combination.

Before testing:

- Confirm that the adapter, VTX, antennas, cables and power supply are compatible and undamaged.
- Use a shielded enclosure, conducted RF setup or otherwise lawful test location. Observe local RF power/channel rules; do not radiate an unlicensed or excessive-power signal.
- Use a calibrated attenuator/coupler or documented repeatable path when changing RF level. Do not handle live antenna connectors or hot-plug RF components under transmit power.
- Synchronize host timestamps and record instrumentation/calibration identifiers. If a measurement cannot be made, mark it unavailable and explain why.
- Capture an untouched baseline before changing receiver settings. Preserve raw logs and recordings; do not report only selected successful runs.

## 2. Configuration record

Record for every test session:

- App commit SHA, APK hash/build identifier, build variant and install source.
- Android device model, SoC, Android/API version, kernel/build, display model/resolution/refresh rate and thermal state.
- RTL8812BU adapter manufacturer/board/revision, USB VID:PID, driver/firmware, OTG cable/hub, negotiated USB link speed and power arrangement.
- HDZero VTX model/firmware, camera, channel, output mode/resolution/frame rate, configured RF power and antenna configuration.
- Antenna model, connector/cable, placement/orientation, separation and any attenuator/coupler (including calibration date and insertion loss).
- Receiver settings: gain mode (automatic/manual/chip), manual gain value, sample rate, hide-bad-blocks level, OSD, max-screen-Hz, Vsync/front-buffer mode and all relevant picture options.
- Ambient/device temperatures, power source, battery/USB state and background workload.
- Instrument model, firmware, calibration date and measurement uncertainty where applicable.

Attach setup photographs and a wiring/RF-path diagram. Redact device identifiers only if necessary, but retain enough information to reproduce the setup.

## 3. Run procedure and evidence rules

1. Start from a documented clean app/receiver state. Record the exact settings and app commit before each run.
2. Start the VTX and wait for its configured mode to stabilize. Start acquisition and record time to first valid decoded frame, not merely time to USB open or a provisional lock.
3. Keep the scene and RF path fixed while comparing settings. Change one variable at a time; identify every intentional change in the run log.
4. For repeatability, perform at least three independent cold acquisitions for each required mode and repeat lifecycle/recovery tests at least three times. Preserve every run, including failures.
5. For controlled RF tests, record calibrated input level at the receiver reference plane for each step. Include step direction, dwell time and whether the level is increasing or decreasing.
6. Save timestamped app logs, diagnostics, screen capture and raw IQ where permitted. Keep original files and record SHA-256 hashes in the results manifest.
7. Record PASS/FAIL/NOT RUN for each row in the matrix below. A missing metric is NOT RUN, not PASS.

## 4. Required live test matrix

### A. Acquisition, mode identification and stability

- Test every supported live mode available from the target VTX and explicitly list mode, resolution and frame rate. Do not infer support from a synthetic fixture.
- For each mode, perform the repeat cold acquisitions above; record time to first valid frame, lock/loss events, mode transitions, valid frame rate and dropped frames.
- Verify correct channel/mode identification and stable output during an uninterrupted run.
- Power-cycle the VTX while the receiver remains active; verify loss is detected and valid output reacquires without restarting the app.
- Test off-channel and VTX-off conditions. Verify there is no false stable lock and no stale picture represented as live.
- Record carrier/clock/EVM or equivalent diagnostics when the implementation exposes them; label unavailable metrics explicitly.

**Pass evidence:** all tested modes are identified correctly; valid frames are produced after acquisition and after the documented VTX restart; no stale image is presented as current during loss. Acquisition-time and frame-rate targets must be declared before testing from the selected VTX mode/specification and measured baseline. Do not invent targets after seeing results.

### B. Gain-control behaviour

- Exercise application automatic gain, manual gain and chip-owned AGC as separate ownership modes. Record which component owns gain and requested versus reported/applied values.
- At a fixed scene, sweep calibrated RF input from weak through nominal to strong levels and back down. Record each level, dwell time, gain transition, clipping/shape metric, EVM and lock/loss state.
- Verify gain backs off as input becomes strong and recovers as input weakens, without persistent oscillation or stuck gain.
- Repeat with a strong nearby interferer only where the RF setup can control and document it, and with the VTX off.
- Verify manual gain remains at the requested setting where manual ownership is selected; document any hardware clamp or unsupported value rather than treating it as an app defect.

**Pass evidence:** the selected owner controls gain as configured; gain transitions are bounded and settle under a stable input; recovery occurs in both sweep directions; no persistent oscillation, clipping-induced lock failure or stale gain state remains. Establish numeric settling/clip limits from the adapter/VTX baseline and product requirements before the run; record them in the session sheet.

### C. Bad-block hiding

- Use the same live scene and fixed RF path for paired captures with hiding disabled and enabled.
- Apply repeatable attenuation/fade steps and restore the original level. Record calibrated level, dwell time, affected-block counters and visible output at each step.
- Verify uncertain blocks retain prior content only for the implementation's documented bounded hold; valid new blocks replace them promptly.
- Verify the feature does not freeze a whole frame, preserve stale OSD indefinitely, or hide consistently valid content.
- Record visible artifacts, recovery time, configured threshold/level, affected-block count and decoder CPU cost.

**Pass evidence:** compared with the disabled baseline, hiding reduces visibly corrupted blocks in the tested degraded-signal intervals without introducing whole-frame freeze, indefinite stale content or persistent loss of valid blocks. Keep paired source captures and annotate the exact intervals used for comparison.

### D. OSD and rendering path

- Compare HDZero OSD alignment, text, edges and transparency against a documented VTX/goggles reference for the same scene and mode.
- Exercise each supported strip-rendering and Vsync/full-frame option. Check for tearing, stale strips, missing/duplicated rows, incorrect field order and OSD trails.
- Where front-buffer rendering is supported, compare it with compositor rendering and record the presentation mode actually reported by the app. Mark unsupported modes NOT RUN with device/OS reason.
- Measure internal capture-to-render/present timing separately from optical glass-to-screen latency. For optical latency, use a calibrated LED/camera or equivalent method, report frame rate, sample count, exposure/timing method and uncertainty.
- Repeat at each tested display refresh rate and record thermal/performance state.

**Pass evidence:** complete correctly ordered frames and correctly positioned OSD are observed in every supported tested path, without persistent tearing or stale regions. Report timing distributions (not only averages) and compare to a predeclared baseline/requirement. Internal timestamps are not optical glass-to-screen latency.

### E. USB, lifecycle and sustained operation

- Exercise USB detach/reattach, app background/foreground, receiver stop/start, retune, VTX power-cycle and device screen off/on. Repeat each transition at least three times.
- Verify a new stream generation does not reuse stale frame, OSD, gain, synchronization or decoder state from the previous stream.
- Run a continuous live session for a duration declared before the run. Record exact duration, frame rate, queue high-water marks/overflows, USB errors, decoder losses, CPU, memory, temperature, power and thermal throttling.
- Include a start/stop cycle after the sustained run and verify clean reacquisition.

**Pass evidence:** no crash, deadlock, unbounded queue growth or unrecovered stale state; every tested lifecycle transition returns to valid live output or reports a clear acquisition failure. Any unexplained USB errors, frame loss or thermal throttling must be recorded and investigated rather than silently excluded.

## 5. Results matrix

Copy this table into the session report and add one row per mode/configuration/run. Use PASS, FAIL or NOT RUN only.

| Test ID | Mode / configuration | Repetitions | Result | Evidence paths / hashes | Failure or limitation |
|---|---|---:|---|---|---|
| A1 Acquisition and mode lock | | | NOT RUN | | |
| A2 VTX loss and reacquisition | | | NOT RUN | | |
| A3 Off-channel / VTX-off | | | NOT RUN | | |
| B1 Automatic gain sweep | | | NOT RUN | | |
| B2 Manual and chip-owned gain | | | NOT RUN | | |
| B3 Strong-signal / interferer recovery | | | NOT RUN | | |
| C1 Bad-block hiding paired comparison | | | NOT RUN | | |
| D1 OSD correctness | | | NOT RUN | | |
| D2 Strip / Vsync / front-buffer paths | | | NOT RUN | | |
| D3 Internal and optical timing | | | NOT RUN | | |
| E1 USB and app lifecycle | | | NOT RUN | | |
| E2 Sustained operation | | | NOT RUN | | |

## 6. Evidence package

Attach one session directory containing:

- README or report with session ID, operator, date/time/time zone, test commit, APK hash and a summary of PASS/FAIL/NOT RUN.
- Setup photographs, wiring/RF-path diagram and full device/adapter/VTX/camera/antenna/display configuration.
- Exact receiver settings and firmware/software versions.
- Raw IQ recording where permitted, timestamped app/system logs, diagnostics export and screen recordings.
- Per-mode acquisition time, frame rate, lock/loss counts, dropped frames and carrier/clock/EVM readings where available.
- Gain sweep table with calibrated input levels, requested/applied gain, clipping/shape metrics and recovery observations.
- Hiding enabled/disabled paired captures, attenuation levels, affected-block counts and annotated visible results.
- OSD/rendering comparisons, actual presentation mode and timing distributions with uncertainty.
- Lifecycle transition log and sustained-run CPU/memory/temperature/queue/USB metrics.
- Failed, interrupted and rejected runs with reasons; do not delete failed runs from the record.
- SHA-256 manifest for all raw evidence files. Preserve originals; derived plots must identify their source files and processing steps.

## 7. Acceptance and reporting

- Every required matrix row is PASS, or explicitly accepted as NOT APPLICABLE with a device/OS limitation and reviewer rationale. NOT RUN and unexplained FAIL rows block acceptance.
- No crash, deadlock, unbounded queue growth or stale state across tested lifecycle/stream-generation changes.
- Live lock and decoded frames recover after the documented acquisition and restart sequences.
- Gain ownership follows the selected mode; transitions are bounded and stable under fixed RF input.
- Bad-block hiding reduces visible corruption without freezing the image or preserving stale content beyond its documented hold.
- OSD and rendering modes show complete, correctly ordered frames in every supported tested path.
- Compare all metrics against thresholds declared before testing. If a requirement has no threshold, report the measured baseline and leave the requirement open; do not retroactively choose a passing threshold.
- Report actual device/mode-specific results. One adapter/phone combination does not establish compatibility with other hardware.
- Keep physical glass-to-screen latency distinct from internal software timing and synthetic replay results.
- A reviewer must inspect the raw evidence, hashes, failed runs and uncertainty before acceptance. Do not claim production readiness or close this gate until that review is recorded.

## 8. Current status

**NOT RUN.** No live HDZero/RTL8812BU validation is claimed by this document or its creation. The physical adapter, VTX, Android host and measurement setup must be supplied before this gate can be completed.
