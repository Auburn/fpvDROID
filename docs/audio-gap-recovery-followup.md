# Audio dropout recovery follow-up

This follow-up to merged PR #46 separates a narrowly scoped native transient-rejection improvement from the larger audio-gap recovery redesign. It does not claim that all dropouts are repaired.

## Implemented in this PR

- Qualify sustained carrier loss over 2 ms (500 samples at 250 kS/s) while preserving the existing 20 ms carrier reacquisition qualification.
- Detect impulse power against the pre-existing power estimate and freeze the power-moment estimator on burst samples, preventing an impulse from raising its own detection threshold.
- Hold the FM discriminator output during burst samples so an impulse cannot become a large step in the delay line.
- Carry a transient marker through the existing 10 ms delay and apply a smoothed attenuation envelope to the matching output interval.
- Add phase-disturbance regression coverage at multiple amplitudes, continuous per-block carrier assertions, PCM-presence checks, and sustained-loss closure coverage.
- Keep settings-page compaction out of this audio PR; it is tracked separately.

## Native transient behavior

The decoder maintains exponentially averaged subcarrier power moments. Burst detection is evaluated against the previous estimate before the estimator is updated. Burst samples are excluded from both moment updates and from the FM hold update. This prevents a large sample from inflating the threshold and freezing the discriminator output.

The decoder still requires 500 consecutive bad mid-rate samples before closing an open carrier. Reacquisition still requires 5000 consecutive good samples. Transient markers are stored alongside the 10 ms delayed audio samples. When a marked sample reaches the output, a 1 ms attack/release envelope attenuates the affected interval rather than passing a click or closing the carrier for a short isolated event.

This is impulse rejection, not a calibrated RF CNR threshold change. The existing spread and minimum-level thresholds are unchanged. Synthetic tests do not replace validation with real VTX IQ captures.

## Still unresolved: end-to-end audio gaps

1. Carry explicit carrier-state and discontinuity metadata alongside PCM. Distinguish carrier mute, producer underrun, queue overflow/stale trim, and explicit IQ gaps. Do not infer carrier state from PCM amplitude.
2. Handle empty-queue playback underruns explicitly; an empty producer queue currently bypasses the Kotlin filler.
3. Correct short-gap delay-line recovery without replaying stale PCM. Keep short stream holes distinct from retunes and long discontinuities.
4. Evaluate sticky subcarrier lock and controlled rescanning after sustained loss; retain legitimate 6.0/6.5 MHz reacquisition.
5. Replace the arbitrary PCM loop with bounded concealment only after reliable loss metadata exists. Use a monotonic episode deadline that noise cannot reset, contiguous history, a decaying concealment signal, and a smooth transition to comfort noise or silence. Keep synthetic concealment out of DVR recordings.
6. Measure audio-on/off impact on the demodulation thread and video delivery. Compare audio disabled, audio enabled with fill disabled, and audio enabled with fill enabled on the Galaxy Tab S8+.

## Validation

Automated native tests must cover:
- Continuous carrier state across phase disturbances at several amplitudes.
- No complete PCM mute hole in the delayed output window around an isolated disturbance.
- Sustained carrier loss still closes squelch.
- Existing 6.0/6.5 MHz tone recovery, absent-carrier muting, arbitrary block sizes, short-gap behavior, and rate trimming.

Android unit tests, Android build, real-VTX captures, and Galaxy Tab S8+ playback/video profiling remain required before declaring the implementation hardware-validated.
