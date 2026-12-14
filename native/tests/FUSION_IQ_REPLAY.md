# FUS-008 independent IQ replay

## Purpose and limits

The `fusion_iq_replay` native CTest exercises the FUS-008 line-fusion runtime with a deterministic synthetic PAL and NTSC composite-video source. It FM-modulates that source into complex baseband IQ and feeds two independent `FrontEnd` decoder instances.

This is a hardware-free software regression fixture. It checks that two independently clocked decoder paths can lock, produce completed rows, recover relative timing, and feed fused rows through the bounded runtime. It does **not** establish RF-to-display latency, physical adapter path skew, or production performance.

## Impairments exercised

The two synthetic paths carry the same transmitted picture but have independently configured path conditions:

- A-path sample delay: 0 samples; B-path delay: 3.25 samples (fractional delay included).
- A-path receiver-clock drift: -35 ppm; B-path drift: +145 ppm, with distinct timestamp epochs.
- B-path callback-arrival delay: 120 microseconds; deterministic row-dependent callback jitter is applied to both paths.
- Independent deterministic noise streams and different noise amplitudes (12 and 24 in the fixture's IQ amplitude units).
- Slow deterministic amplitude fading with a path-specific phase offset.
- One deliberately dropped B completed-line callback after the live relative-clock estimator has reached `Locked`, at the first B picture row at or below row 50. This leaves a meaningful same-field recovery window after clock acquisition. Recovery is asserted only when a fused output has the same B-local field sequence and parity as the dropped row, with a later picture-row identity; a later field alone cannot satisfy the assertion.

The source is grayscale and has no colour burst. The test therefore disables the quality estimator's colour-validity requirement in this fixture only; production defaults are unchanged.

## Assertions

For both PAL and NTSC, the test requires:

- Both FrontEnds acquire decoder lock without reported losses.
- Both paths produce more than 100 completed rows.
- The deliberate B callback drop occurs and fused output resumes on a later picture row within that same B-local field sequence and parity.
- Every completed row offered to the runtime is accepted (no queue rejection).
- The live relative-clock estimator reaches its locked state.
- The runtime emits fused rows during replay and after the deliberate same-field B-row drop.
- Both input queues remain within the configured fixed capacity.

The test also checks output width and field metadata for every emitted row. A passing synthetic replay is evidence for these software invariants only; it is not calibration of a physical RTL8812BU adapter.

## Run locally

From the repository root, configure the hardware-free native build, build the dedicated replay test, and run it:

```sh
cmake -S native -B build/fusion-replay \
  -DCMAKE_BUILD_TYPE=Release \
  -DFPVDROID_RADIO=OFF
cmake --build build/fusion-replay --parallel 2 \
  --target kp_fusion_iq_replay_tests
ctest --test-dir build/fusion-replay \
  --output-on-failure -R '^fusion_iq_replay$'
```

The standard native CI job also builds and runs this target as part of the complete CTest suite. The dedicated synthetic PAL/NTSC recording replay job is a separate smoke test and should not be confused with this dual-FrontEnd IQ test.

## Hardware acceptance still required

The RTL8812BU exposes two same-frequency antenna observations from one USB device; it is not two independently tunable receivers. Before claiming hardware performance, measure the actual adapter path skew, sustained callback latency, queue behaviour under real USB load, and RF fade/recovery performance on the target hardware. Record adapter revision, driver/firmware, host/device configuration, test setup, sample count, and uncertainty with those results.
