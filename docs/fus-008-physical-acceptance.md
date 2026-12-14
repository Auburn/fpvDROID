# FUS-008 physical RTL8812BU acceptance protocol

**Status: NOT RUN — hardware evidence required.** This document defines the target-device checks for issue #76. Synthetic IQ replay, native tests, Android emulator tests and software soak tests do not count as physical acceptance.

## Scope and hardware boundary

- One host-facing RTL8812BU USB adapter, tuned to one RF channel.
- Two logical antenna observations (A/B) from the same tuned channel. This is not a two-tuner or phase-coherent IQ-combining setup.
- Target Android device, actual USB/OTG connection, two antenna paths and a real analog FPV video transmitter/camera.
- Preserve the existing single-receiver path when Fusion is Off. Fusion remains opt-in.

Record the adapter chipset/board revision, USB VID:PID, phone/tablet model, Android/API level, app commit, antenna types/placement, RF channel, transmitter/camera, video standard, USB link speed and ambient/device temperature.

## Required test setup

1. Verify the adapter and single-receiver path first. Record a stable baseline before enabling Fusion.
2. Use a documented RF split/combiner arrangement so A and B receive the same transmitted video. Record cable lengths, splitter/attenuator models and any calibrated differential delay.
3. Where possible, insert a known differential path delay or independently controlled attenuation on A and B. Do not infer path skew from decoder-local timestamps alone.
4. Fix the RF channel, transmitter output, antenna geometry and device power state for each comparison. Record any changes.
5. Capture the Signal-tab diagnostics and a screen recording/log for every run. Keep raw measurements, rejected attempts and failures.

## Test matrix

### A. Single-receiver compatibility

- Fusion Off: exercise the existing receiver path and record decoded output, lock/recovery, CPU, memory, USB errors and dropped data.
- Confirm the Fusion feature is disabled by default and that Off does not route rows through the fusion runtime.
- Compare the output against the established single-receiver baseline. Any difference must be explained and measured; do not assume software byte-parity tests establish hardware equivalence.

### B. Same-frequency A/B pairing and registration

- Enable Fusion (the new mode) with both antenna paths receiving the same video. Record Off, Best and Combine as separate control/reference runs, but do not count them as Fusion acceptance.
- Confirm the Signal tab identifies Fusion as active and reports independent A/B decoder and fusion diagnostics during the run.
- Exercise PAL and NTSC separately.
- Verify stable row pairing, field parity and picture-row correspondence under equal-path conditions.
- Introduce known A/B path delay and bounded attenuation changes. Record measured pair skew, relative clock offset/drift/uncertainty, registration confidence/error and rejection counts.
- Confirm that source-local decoder counters are not treated as a shared clock or cross-channel identity.

### C. Independent path degradation and recovery

- Attenuate or interrupt A while B remains usable, then reverse the paths.
- Exercise brief fades, sustained loss, recovery, retune and decoder reacquisition.
- Verify deterministic freshest-valid single-source fallback and return to paired output only after confidence is re-established.
- Confirm stale, future, mismatched, uncertain or unregistered pairs are rejected and never stall the display path.

### D. USB, lifecycle and sustained-load behaviour

- Exercise USB detach/reattach, app background/foreground, receiver stop/start, retune and channel reopen.
- Run a sustained session long enough to expose queue growth, thermal throttling and callback scheduling problems; record the exact duration rather than assuming a nominal soak passed.
- Record queue depth/overflow, pair age/skew, rejected pairs, drift/holdover state, fallback reasons, dropped rows, decoder lock, CPU, memory, temperature and display callback timing.
- Verify bounded queues and that a source restart/generation change cannot leak stale rows into a new session.

## Evidence template

For each configuration, attach:

- Device/adapter/USB/RF setup and photographs or wiring diagram.
- App commit SHA and build identifier.
- Video standard, RF channel, transmitter/camera, attenuation and calibrated path-delay settings.
- Start/end times and exact run duration.
- Raw diagnostic logs and screen recording.
- Pair skew and drift observations, uncertainty, registration confidence, queue high-water marks/overflows, fallback/recovery counts, CPU/memory/temperature and dropped-row statistics.
- Failed/rejected attempts and the reason each was excluded from valid-run summaries.
- Comparison against Fusion Off, with callback-to-display timing clearly separated from RF-to-display or glass-to-glass latency.

## Acceptance and reporting

- No mismatched rows reach the selector or renderer.
- Pairing/registration uncertainty, queue overflow, generation changes and channel loss cause deterministic single-source fallback without blocking the video path.
- Fusion Off preserves the existing single-receiver behaviour.
- Report measured pair skew, drift, added latency and uncertainty separately. Do not invent pass thresholds before a calibrated baseline exists; record the observed distribution and agree thresholds against the actual measurement uncertainty.
- A successful emulator test or synthetic replay is not physical acceptance.
- Do not claim production readiness until the real adapter/device matrix and evidence above have been reviewed.

**Current result:** NOT RUN. No physical RTL8812BU acceptance is claimed by this document or its creation.
