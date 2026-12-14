# FUS-008 Android diversity runtime integration

## Hardware contract

The current RTL8812BU stream contains two raw antenna-path IQ lanes in each bank. They are two observations of the same tuned RF channel, not independent tuners. Fusion diversity may decode A and B independently to recover from path-specific fades, but it must not be presented as simultaneous reception of two different RF channels.

The existing `Radio` path combines or selects these lanes before one `FrontEnd`. That path remains the default and must remain behaviorally unchanged.

## Required runtime topology

1. On explicit fusion-diversity enable, instantiate two independent analog `FrontEnd` objects at the same sample rate and carrier shift. Each owns its own demodulator, sync detector, line PLL/flywheel, decoder state and generation identity.
2. Unpack raw path A and raw path B from the same `Bank`; do not run `Combiner::process()` before the two front ends.
3. Demodulate A and B independently on the DSP thread. Queue each discriminator block with its matching `FrontEnd` owner and source identity; preserve ordering and mark both streams discontinuous on a bank gap, stream restart, retune, rate change or mode transition.
4. Decode each block on the existing decode worker. Each completed-line callback copies its borrowed pixels immediately through `FusionLineRuntime::push_a()` or `push_b()`. The callback must not retain `CompletedLine::pixels`.
5. Run `FusionLineRuntime::process()` on one consumer thread only. Keep the existing live clock lock; never infer shared clocks or feed corrections into either decoder.
6. Assemble selected/fused rows into a frame/strip output with the same dimensions, field semantics and `LineTimes` contract as the current `FrameSink`. Reject mixed PAL/NTSC, field parity, picture-row order or shared input-stream generation; do not compare decoder-local `field_sequence` or `decoder_generation` across A/B sources. Honor `PictureOpts::strips` and `PictureOpts::smooth_lines`, and never publish partially stale rows.
7. If either lane is unavailable, the runtime must produce deterministic single-source output within the bounded wait/age policy. If neither source is eligible, emit no new row; do not stall or block the decoder.

## Lifecycle and compatibility

- Fusion diversity is explicitly selected; default remains the existing single `FrontEnd` plus current antenna combiner behavior.
- Retune, rate fallback, stream generation change, decoder recreation, close/open and mode changes destroy/reset both front ends, fusion queues, clock lock and frame assembly state together.
- Existing optical `LineSink` instrumentation remains independent and must not become the fusion transport.
- The A/B antenna paths share RF tuning and gain. Status/UI must call this antenna diversity, not dual-channel reception.
- Do not silently duplicate path A into B when path B is absent.
- Do not change the existing single-receiver output or its callback timing when fusion diversity is disabled.

## Validation gates

- Native tests: independent decoder generation/gap handling, frame assembly across fields, PAL/NTSC and parity boundaries, 32-row strip cadence, smooth upper/lower field interpolation, one-lane loss/recovery, queue overflow, source restart, stale rows and deterministic fallback.
- Android tests: enable/disable lifecycle, retune and reopen lifecycle, output frame dimensions/strips, UI-thread nonblocking behavior, and single-receiver regression.
- Synthetic A/B IQ replay must apply independently configurable delay, clock offset/drift, jitter, noise and fades; identical duplicated IQ alone is not sufficient.
- Hardware acceptance must measure path-specific delay/skew and sustained output latency on a real RTL8812BU adapter. Synthetic tests must not be described as hardware calibration.

## Implementation status

The native pairing, registration, quality selection, bounded fallback and live relative clock-lock primitives are in the main branch. This PR adds a reusable field assembler in `native/dsp/fusion_frame_assembler.h`, and extends `FusionRuntimeResult` to carry the selected row's PAL/NTSC, field, row, generation and common-clock timestamp metadata. The assembler preserves the existing `FrameSink` contract: line doubling or edge-based smooth interpolation, decoder-compatible 32-field-row strips, final partial strips, and first/last row timestamps. It rejects partial fields, row gaps, duplicate row-zero callbacks and mid-field shared-stream identity changes. Hardware-free tests cover these boundaries.

The current implementation now has an explicit Android Signal-tab Fusion setting (analog only) and a native runtime path:

- On a two-path RTL8812BU analog watch, raw A and B IQ are unpacked before the legacy combiner and demodulated by two independent `FrontEnd` instances. Each owns its own sync/flywheel/decoder and generation identity. No timing correction is fed back to either decoder.
- Completed-line callbacks copy rows into the separate bounded `FusionLineRuntime` queues. The decode worker consumes them, learns relative offset/drift from corresponding rows, applies registered quality selection/fusion, and sends selected rows through `FusionFieldAssembler` to the existing `FrameGate`/screen sink.
- The assembler is prepared before callbacks and honors the active `PictureOpts::strips` and `PictureOpts::smooth_lines` modes. It batches strips at the decoder's 32-field-row cadence (with the upper smooth field waiting for its interpolation support row), emits the final partial strip, and otherwise publishes one complete field frame. Source/generation changes, row gaps and field identity changes fail closed until a clean field boundary.
- The existing Off/Best/Combine paths remain separate. Fusion requires two physical antenna IQ paths; HDZero deliberately keeps its existing decoder path.
- Status now includes queue depth/overflow, fused/fallback/no-output totals, fallback/rejection reasons, per-lane pair age, pair skew, relative clock offset/drift/uncertainty validity, clock observation/rejection counts and registration validity/confidence/error.
- Each callback also records host steady-clock arrival separately from receiver-local source timestamps. Arrival time drives freshness and deterministic fallback without assuming the two source clocks are shared; calibrated source timestamps drive pair alignment. The current fused FrameSink `LineTimes` value is therefore a callback-to-display proxy, not an RF-to-display measurement.

This is implementation progress, not acceptance. Exact-head native Release + ASan/UBSan + Android CI must pass; add independent A/B IQ replay with controlled delay/drift/jitter/fades; verify single-receiver output is unchanged; and measure real adapter path skew and sustained latency. No hardware calibration or production-ready fusion claim is made until those gates pass.


## Live Fusion diagnostics

When Fusion is selected, the Android Signal page's diagnostics now show the runtime's live counters and estimates:

- Fused rows and A/B single-source fallback rows.
- Current bounded queue depths and queue overflows.
- Last paired-row callback skew.
- Relative clock uncertainty and drift once the clock fit has enough observations; otherwise the UI says that the clock is acquiring.
- Registration confidence when the most recent registration succeeded.
- Pair, registration and stale-row rejection counts.

These are runtime health indicators, not RF-to-display latency measurements. Callback-arrival timestamps are host-monotonic; they do not include a calibrated camera-to-panel path. Counters are cumulative for the active runtime and reset when that runtime is recreated.

## Long-duration software soak

The native runtime test suite includes a deterministic 30-minute simulated soak at 60 completed rows/s (108,000 rows), a one-second paired-fusion burst every minute, with single-source fallback between bursts. It checks ordered fused/fallback output, stable pixels, both paths being exercised, no stale-row rejects, and bounded fixed-capacity queues. This is a simulated scheduler/runtime soak, not a 30-minute USB or RF hardware test.

Run it with the existing native test target:

```sh
cmake -S native -B build -DCMAKE_BUILD_TYPE=Release -DFPVDROID_RADIO=OFF
cmake --build build --parallel 2 --target kp_fusion_line_runtime_tests
ctest --test-dir build --output-on-failure -R '^fusion_line_runtime$'
```

## Comparative hardware acceptance procedure

A meaningful Off / Best / Combine / Fusion comparison must use the same physical adapter, antenna placement, channel, VTX power, camera scene, display mode and recorded test duration. Alternate modes in a randomized order to reduce environmental bias. For each mode, capture at least 10 minutes across repeatable static and moving scenes and record:

- Decoder lock fraction, lost/rephased fields, and dropped USB/decode blocks.
- A/B SNR and, where available, combined-path SNR.
- Fusion fused/fallback rows, queue overflows, pair skew, clock uncertainty/drift and registration confidence.
- Phone CPU/load, temperature and sustained frame rate.
- Objective frame quality against a simultaneously captured reference, plus blinded visual preference.

Report per-run values and uncertainty, not only a pooled average. Do not compare the Fusion callback-to-display estimate with a claimed RF-to-display latency. The app does not currently have a calibrated camera/display photodiode loopback or panel scanout fence; those remain separate optical instrumentation work.

## Hardware acceptance still outstanding

Software diagnostics and deterministic stress tests do not validate the USB controller, antenna switch/trace mismatch, RF fading, Android thermal throttling or display scanout. Before removing the draft status, test the actual RTL8812BU adapter on the target phone, record adapter/driver/Android versions, run repeated USB detach/reattach and retune cycles, and measure physical A/B path skew with an RF split/known-delay setup. A physical comparison report and calibrated latency measurement must be attached before making production performance claims.
