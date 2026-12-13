# 003 — LAT-001 ROI observer slice

TASK ID: #78 / LAT-001. STATUS: PARTIAL.
Base: #99 merged to main as `1c6c30e4e39c1c4ae01ccf40d4d7631d800e0457`.
Branch: `agent/claude-1/lat-001-slices`.

## Implementation
- Adds `OpticalRoiObserver` for configured picture-row and luma-bin regions.
- Uses explicit validity flags, hysteresis thresholds, unique-row accounting, and source/decoder generation tracking.
- Emits first-pixel evidence separately from full-ROI evidence. Mixed, under-covered, undecided, or invalid rows are not interpolated.
- Keeps the observer fixed-storage and allocation-free after construction.
- The dense raster polling implementation is inherited from #99: 2048-row batches are drained on a dedicated HandlerThread, not the UI thread.
- The overlay explicitly states that HWUI frame-commit time is not physical panel scanout time.

## Decoder coordinate semantics and current limit
- In `native/dsp/video.cpp`, `CompletedLine.picture_row` is populated from `l.k`, the row index within the current field; it is not a full-frame row coordinate.
- `field_sequence` increments at each field boundary, and `field_parity` identifies that field's parity.
- Consequently, `OpticalRoiObserver.full_valid` currently means that the configured ROI rows were consistently observed within one decoded field. It does **not** mean that both parities of a reconstructed frame have completed.
- The observer rejects unknown or inconsistent parity, but it does not yet pair adjacent opposite-parity fields. A future full-frame metric must explicitly combine the two field parities, verify matching source/decoder generations and adjacent field sequence, and timestamp completion only after both required parity sets are covered.
- ROI coordinates still need an explicit mapping from the displayed target patch to field-local decoder rows and horizontal luma bins. Until that mapping and the two-field combiner exist, the current result must not be labelled full-frame latency.

## Tests
- Native observer tests cover stable fields, within-field transitions, final-field flush (including a final in-field transition), missing/undecided/flagged rows, generation changes, invalid configurations, non-finite/reversed timestamps, and unknown/mixed field parity.
- A synthetic PAL-field end-to-end sequence recovers an injected 140 ms delay through `OpticalLatencySession`. This validates the native classifier/correlator path only, not Android or physical measurement.
- The hardware-free Release CTest job runs the complete native suite with a 60-second per-test cap. The ASan/UBSan job is intentionally limited to the six optical-pipeline tests (`optical_line_capture`, `optical_roi_observer`, `optical_latency`, `optical_sequence`, `optical_correlation`, `optical_session`), each capped at 60 seconds; unrelated long-running integration tests are not duplicated under sanitizers.
- No physical camera/display validation is claimed.

## Remaining work
- The observer is not yet connected through JNI to `OpticalLatencySession`.
- ROI selection/alignment UI and target-to-decoder coordinate mapping remain open.
- Adjacent opposite-parity field pairing/reconstruction is required before claiming a complete-frame metric.
- HWUI frame commit is not a physical panel-presentation/scanout timestamp. No physical latency value is produced.
- Issue #78 remains open until the complete measurement path, Android lifecycle handling, and hardware validation are finished.
