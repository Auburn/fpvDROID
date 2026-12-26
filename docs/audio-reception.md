# Analog audio reception pipeline

**Status: native DSP, bounded JNI transport, foreground AudioTrack playback and DVR audio capture are implemented.** Audio → Audio controls live playback independently of DVR routing; Audio → Fill gaps optionally conceals near-silent live-playback dropouts for up to one second using a bounded loop of recent PCM. The concealment runs only in the Android live-playback worker and never changes DVR samples. DVR audio is a stereo AAC track: Device microphone is left, mono analogue VTX audio is right; Both preserves the two sources in separate channels. HDZero has no VTX audio input, so VTX is omitted from HDZero clips (Both records Device only). Real-VTX characterization and on-device profiling remain outstanding. `native/dsp/audio.h` and `audio.cpp` implement a composite FM discriminator, 6.0/6.5 MHz subcarrier selection, decimation, subcarrier demodulation, carrier qualification, de-emphasis and 48 kHz mono output. `FrontEnd::set_audio_sink()` enables the branch and delivers PCM on the demodulation thread. The tap is implemented for the 32-bit path and the ARM64 16-bit halfband path. Real-VTX validation, detailed queue/carrier diagnostics and on-device profiling remain outstanding.

## Goals

- Recover analogue audio alongside analogue FPV video without changing video timing, lock or output.
- Keep audio independent of PAL/NTSC line and frame assembly.
- Keep audio processing disabled when live audio is off, with bounded CPU and memory use when enabled.
- Start from one selected RF source; add diversity behavior only after the single-source path is proven.
- Keep VTX audio and Android-device recording sources distinct in the DVR layer.

## Signal path

The audio branch must **not** be taken from the composite FM-discriminator output downstream of the adaptive channel filter. That filter is video-oriented, dynamically changes bandwidth with reception/sync quality, and can severely attenuate the audio intercarrier when it narrows. A downstream tap would make audio level and intelligibility depend on video filter state.

The VTX sound is an FM subcarrier inside the composite signal, which in turn frequency-modulates the RF carrier. Mixing the raw RF IQ down by 6.0/6.5 MHz does not isolate it: video FM moves those sidebands too. The standalone decoder therefore takes IQ after the halfband and before the adaptive video channel filter, performs its own full-bandwidth composite discriminator, then mixes the recovered composite down to the selected audio subcarrier. The video path remains unchanged.

~~~mermaid
flowchart TD
  A[RTL8812BU IQ stream] --> B[RF tuning / channel selection]
  B --> C[Halfband stage]
  C --> D{IQ branch before adaptive video filter}
  D --> V[Existing adaptive channel filter]
  V --> W[Existing video discriminator / decoder]
  D --> E{Audio enabled?}
  E -->|No| X[Audio DSP stopped / bypassed]
  E -->|Yes| F[Audio NCO: select 6.0 or 6.5 MHz]
  F --> G[Complex mix to zero IF]
  G --> H[Fixed wide audio-channel LPF]
  H --> I[Rate reduction: 20/40 MS/s to few 100 kS/s]
  I --> J[Audio subcarrier discriminator]
  J --> K[Carrier / deviation / transient qualification]
  K --> L[De-emphasis and audio LPF]
  L --> M[Adaptive-rate resampler to 48 kHz PCM]
  M --> N[Bounded native PCM bounded PCM queue]
  N --> O[Batched JNI PCM handoff]
  O --> P[Android AudioTrack]
~~~

The tap is implemented in `demod.cpp` before `_chan->run`; in `half_demod.cpp` it reads `_yr/_yi` immediately after `halve()` and before `ChannelFilter::run16`. The 16-bit halfband samples are converted to 32-bit complex samples for the shared decoder. `set_audio_sink()` must be called before streaming; an empty callback disables the decoder. The callback runs synchronously on the demodulation thread and only copies PCM into a bounded one-second native queue. Live monitoring discards the oldest samples back to 30 ms when its queue exceeds 60 ms after a stall; the DVR queue deliberately does not use this freshness policy, preserving recording continuity and reporting only capacity-overflow drops. JNI drains both queues in batches; the Android AudioTrack worker performs blocking output writes away from the DSP and video threads. Queue occupancy drives a slow ±500 ppm resampler correction toward a 30 ms target. This is the steady-state clock-drift loop, not the stall-recovery mechanism: on the next consumer read, the live queue immediately discards stale samples when occupancy exceeds 60 ms and returns to 30 ms. The DVR queue never applies this freshness trim. Positive ppm makes the demodulator produce samples faster, so a queue above target must command a negative correction; a queue below target must command a positive correction. The Android player applies proportional and integral feedback from the native queue depth, and clears accumulated integral windup whenever the native queue reports discarded samples. Signal → Audio disables the DSP branch and flushes queued samples when playback stops.

## Pipeline stages

| Stage | Responsibility | Design notes |
|---|---|---|
| IQ input | Consume the same timestamped receiver stream as video | No second USB reader; preserve ordering, timestamps and stream-gap markers. |
| RF tuning / halfband | Reuse the existing tuned receiver path and halfband processing | Branch after halfband, before the adaptive video channel filter. Verify both 20 and 40 MS/s modes and 8-/16-bit paths. |
| Audio enable gate | Control audio DSP lifetime | When Signal → Audio is Off, stop/bypass audio-only processing. |
| Subcarrier selection | Tune to supported audio intercarrier | Support selectable/detectable 6.0 MHz and 6.5 MHz candidates. Neither is assumed universal. |
| Complex mixer | Translate selected subcarrier to zero IF | NCO phase continuous across blocks; reset/reacquire cleanly after gaps and retunes. |
| Fixed wide channel filter | Reject out-of-band energy without inheriting video filter behavior | Fixed/configurable passband sized for measured deviation and sidebands. Never use the adaptive video filter as the audio filter. |
| Decimator | Reduce processing rate before demodulation | Mix first, then low-pass and decimate from 20/40 MS/s to a few hundred kS/s. Use staged/polyphase filtering where needed; document passband, stopband and alias rejection. |
| Audio discriminator | Recover audio modulation | Implement after confirming target VTX modulation and deviation. Keep state across blocks. |
| Carrier / quality detector | Distinguish valid audio carrier from noise | Detect carrier presence and quality; mute when absent/invalid, with hysteresis and attack/release to avoid chatter. |
| Weak-signal transient handling | Suppress pops caused by impulsive amplitude/phase disturbances | Detect discontinuities before/during discrimination; briefly mute or de-click affected samples. |
| Audio conditioning | De-emphasis and output bandwidth limiting | De-emphasis is transmitter-profile dependent. Audio low-pass is required; optional noise reduction must be measurement-driven. |
| Resampling / clock control | Produce device PCM rate and track playback clock | Stateful resampler to 48 kHz. Adapt its ratio slowly from PCM queue occupancy and, where available, playback timestamp feedback. |
| Buffering | Decouple DSP from Android playback | Bounded SPSC ring; explicit overflow/underflow policy and counters; no unbounded growth or steady-state allocations. |
| JNI handoff | Transfer PCM efficiently to Android | Batch contiguous PCM blocks, not per-sample JNI calls. Define ownership, block size, format, sample rate, channel count and shutdown semantics. Keep JNI calls off the video-critical path. |
| Playback | Output mono PCM | Streaming AudioTrack; lifecycle-safe start/stop, mute, gain, flush on retune/loss and underrun recovery. |

## Subcarrier and VTX compatibility

- Support at least **6.0 MHz and 6.5 MHz** as selectable/detectable candidate intercarrier profiles.
- Do not hard-code one as universal. Confirm carrier frequency, modulation type, deviation and occupied bandwidth against target VTXs and real IQ captures.
- Carrier detection must be independent of video sync quality. If the selected carrier is absent or invalid, output silence rather than demodulated noise.
- Provide controlled reacquisition when a carrier appears, disappears or changes frequency. Use hysteresis and short fades to prevent clicks.
- RTC6705 replacement research is a useful frequency-planning reference, not proof that all VTXs use the same audio scheme: https://hub.allspice.io/AllSpiceMirrors/incutec-OpenVTX/src/branch/main/research/rtc6705-replacement.md

## Filtering options

1. **Fixed wide audio-channel filter — required:** after complex mixing, reject adjacent energy while preserving measured deviation and sidebands.
2. **Decimation filters — required:** anti-alias before every rate reduction; document measured passband ripple and stopband attenuation.
3. **Carrier qualification / mute — required:** prevent raw noise reaching playback when no valid audio carrier is present.
4. **Weak-signal impulse suppression — required behavior:** detect severe amplitude/phase discontinuities and mute/de-click affected intervals.
5. **De-emphasis — profile-dependent:** use the correct time constant for the transmitter/system.
6. **Audio low-pass — required:** constrain output bandwidth and suppress demodulated high-frequency noise.
7. **Hum/tone notch — optional:** enable only for a measured repeatable interferer.
8. **Noise gate/expander — optional, default off:** attack/release and hysteresis required; avoid clipping quiet speech.
9. **Subcarrier limiter — optional:** only if measurements show amplitude noise degrades the discriminator.

## Clocking, buffering and failure handling

- SDR sample clock and Android AudioTrack playback clock are independent and will drift. A bounded ring alone does not solve this.
- Use adaptive resampling (or equivalent rate control) driven by filtered queue-occupancy error and, where available, playback timestamp feedback. Clamp correction to a small documented range and slew it to avoid pitch modulation.
- Define target queue depth, high/low watermarks, maximum latency and recovery behavior. Queue occupancy must remain bounded.
- On a short input gap, fade/mute briefly and mark discontinuity; never replay stale PCM.
- On retune, source change or long loss of lock: mute, flush queued PCM, reset NCO/discriminator/resampler state, reacquire carrier and fade in only after stable detection.
- Handle playback underruns and DSP overruns explicitly; count and expose them in diagnostics.
- Audio playback and queue operations must never block video decode or frame output.
- Use a common monotonic timestamp origin for future A/V recording sync.
- Initial latency target: 20–60 ms end-to-end, subject to measurement. Expose measured latency and queue depth.

## CPU and memory budget

- Audio DSP must be entirely inactive/bypassed when Signal → Audio is Off.
- Decimate before discriminator and audio-rate processing; do not run the full audio chain at 20/40 MS/s.
- Avoid per-block heap allocation in steady-state DSP; use preallocated filter state and bounded buffers.
- Add a profiling milestone on a mid-range Android device while video reception/decoding is active. Measure incremental CPU time, thread scheduling, memory, thermal behavior, audio latency and underrun rate with audio Off and On.
- Set an explicit acceptance budget after measuring a representative baseline; do not invent a CPU percentage before profiling.

## A/B and diversity

Start with the currently selected source (A or B).
- **Best:** follow the video-selected antenna; crossfade briefly on selection changes, resetting/reacquiring audio state as needed.
- **Combine:** combine RF IQ before shared processing only if the existing combiner supplies a suitable coherent stream. Otherwise select the cleaner audio stream; do not blindly average demodulated audio.
- **Fusion:** initially follow the same source-selection decision as video. Avoid per-sample audio fusion because phase continuity and click-free transitions matter.
- If independent A/B audio demodulation is later considered, measure additional CPU and define a click-free source-switch policy first.

## User-facing settings and DVR routing

- **Audio → Audio:** On / Off. Controls live mono analogue VTX audio playback; Off disables the audio DSP path. Available on USB 3 at 20/40 MS/s; the folded USB 2 5 MS/s demodulator does not currently expose the audio tap.
- **Audio → Fill gaps:** Off by default. When enabled, the live-playback worker may conceal a detected near-silent dropout using recent real PCM for no longer than one second. Concealment stops as soon as normal audio returns, and recovered audio is not fed back into the history. It never changes DVR samples. The current PCM-only detector cannot reliably distinguish a carrier-loss mute from a genuine quiet pause, so a quiet pause may also be concealed; keep the option off if that is undesirable.
- **DVR → Audio recording:** Off / Device / VTX / Both.
  - **Device** means audio captured by the Android device's built-in microphone.
  - **VTX** means mono audio recovered from an analogue video transmitter; HDZero clips have no VTX audio.
  - **Both** writes Device to the left channel and mono analogue VTX to the right channel of one stereo AAC track; on HDZero clips only Device is recorded.
- Keep the label **Device**, not **Microphone**, in UI and documentation. The VTX feed may itself originate from an aircraft microphone, so the labels identify the capture path rather than the physical transducer.
- Keep live playback and DVR source selection independent: disabling live VTX audio must not silently change which DVR sources are recorded.

## Implementation sequence

1. **Front-end signal tap (implemented):** branch after RF mixing and optional halfband decimation, before the adaptive video channel filter, for both 32-bit and ARM64 16-bit paths. The optional `FrontEnd::set_audio_sink()` callback feeds a bounded native PCM queue, then JNI and the Android AudioTrack worker. DVR uses a separate PCM queue and AAC input path.
2. **Characterize supported VTX audio:** capture real IQ for target transmitters; measure 6.0/6.5 MHz carrier presence, modulation, deviation, bandwidth and weak-signal behavior. Confirm whether other profiles are needed.
3. **Build standalone native DSP (first version implemented):** composite discriminator, NCO/mixer, fixed wide channel filter, anti-alias filtering/decimation, subcarrier discriminator, carrier qualification, profile-dependent de-emphasis and audio low-pass. Synthetic tests cover both candidate subcarriers, absent/noisy carrier muting, RF loss, arbitrary input block lengths and output-rate trim.
4. **Implement clock-safe PCM transport (first version implemented):** bounded one-second native PCM queue, batched JNI transfer and queue-occupancy resampling correction (±500 ppm). The queue drops oldest samples on overflow. If a DSP/player stall leaves more than 60 ms queued, the consumer discards the oldest samples back to 30 ms before playback resumes; the discarded-sample counter is logged by the Android worker at most once every five seconds. A radio retune or transition to scan/idle/sweep/test clears the native live-audio FIFO and advances an audio generation both before and after the radio accepts the mode change, catching callbacks that were already in flight during the transition. The Android worker observes generation changes and flushes pending AudioTrack data before accepting the new stream. Playback-head timestamp feedback and end-to-end latency measurement remain outstanding; the Android worker now logs submitted-versus-played frame estimates and actual buffer/capacity values.
5. **Integrate Android playback (first version implemented):** Signal → Audio toggle, foreground-only low-latency AudioTrack configuration, 48 kHz mono output, 20 ms requested active buffer with bounded 5 ms underrun growth, playback-head accounting across flush epochs, queue flush on disable/retune and bounded clock correction. Hardware latency and underrun behavior still require on-device measurement.
6. **Add DVR routing/settings (implemented):** Off/Device/VTX/Both selection, runtime microphone permission and stereo AAC recording. Device is left; mono VTX is right; live playback remains independent.
7. **Profile on-device:** compare audio Off/On while video is active on a mid-range Android device; measure CPU, memory, thermal behavior, latency and underruns. Optimize only from measured bottlenecks.
8. **Add diagnostics and validate:** carrier lock/quality, selected profile, audio level, queue occupancy, resampler correction, underruns/overruns, DSP timing and measured latency.

## Prior-art check

A code search of the accessible Piroman1200/Analog-SDR-FPV repository for audio demodulation, subcarrier processing and AudioTrack integration did not return a matching implementation. This is not proof that no reusable code exists: inspect the repository tree and relevant DSP sources manually before starting a duplicate implementation. Reuse only after verifying license compatibility, sample format, modulation assumptions and test coverage.

## Validation matrix

- Synthetic 6.0 MHz and 6.5 MHz modulated carriers; correct recovered tone/frequency and level.
- No-audio VTX / absent carrier: output remains muted rather than emitting noise.
- Carrier appearance, disappearance, frequency offset and reacquisition: no large clicks or stale audio.
- Weak signal while the adaptive video filter changes bandwidth: audio remains independent and intelligible or cleanly mutes.
- Both 20 MS/s and 40 MS/s input modes.
- Both 8-bit and 16-bit input paths, including half_demod.cpp.
- Sustained positive and negative SDR/playback clock mismatch: no unbounded buffer growth and no periodic underruns; adaptive ratio remains stable.
- Injected sample gaps, retunes, source switches, DSP overload, ring overflow/underflow and AudioTrack restart.
- Long-duration simultaneous video/audio operation: no video starvation, memory growth or thermal runaway.
- CPU/memory profiling with audio Off versus On on a representative mid-range Android device.
- DVR Device/VTX/Both routing and independent gain verification.

## Open technical questions

- Which exact VTX/camera audio systems are in scope, and what modulation/deviation do they use?
- Does the halfband output preserve required bandwidth and sample representation in every supported input path?
- Which de-emphasis profiles are required?
- What adaptive-resampler feedback is available on the target Android API/device set?
- Should audio follow the same A/B-selected stream as video, or should both receiver chains be independently decoded?

## First functional acceptance criteria

- Audio can be toggled without restarting video; when Off, audio DSP is inactive/bypassed.
- A known synthetic carrier is recovered at the expected frequency and level for each supported profile.
- No valid carrier produces silence, not raw noise.
- Real captured audio is intelligible without sustained oscillation, clipping or severe pumping.
- Weak-signal/filter transitions do not cause large pops or make audio depend on the adaptive video filter.
- Clock mismatch does not cause unbounded buffering or periodic underruns during sustained operation.
- Video output and lock remain stable with audio enabled.
- DSP/playback handoff has bounded memory use and no steady-state allocations.
- Diagnostics expose carrier lock/quality, profile, output level, buffer occupancy, resampler correction, underruns/overruns and latency.

## Native squelch transient handling

An open carrier is not closed on the first bad mid-rate sample. The decoder requires 500 consecutive bad samples (2 ms at 250 kS/s) before closing squelch; reopening still requires 5000 consecutive good samples (20 ms). Burst detection is evaluated against the pre-existing subcarrier-power estimate, and burst samples are excluded from the power-moment and FM-hold updates so a transient cannot inflate its own detection threshold or become a delayed DC step. A transient marker follows the existing 10 ms delayed audio timeline; the corresponding PCM is attenuated with a smoothed 1 ms attack/release envelope. This is a first-stage impulse rejection measure, not a complete solution for missing PCM, queue underruns, or IQ discontinuities. Real-VTX validation remains required.
