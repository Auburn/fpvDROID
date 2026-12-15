package com.fpvdroid.app

import android.content.Context
import android.view.Choreographer
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.PorterDuff
import android.graphics.PorterDuffXfermode
import android.graphics.RectF
import android.os.Build
import android.os.Handler
import android.os.Looper
import org.json.JSONObject
import android.view.SurfaceControl
import android.view.View
import android.widget.FrameLayout
import android.widget.TextView
import kotlin.math.min

internal class OpticalCallbackGeneration {
    private var value = 0L

    fun begin(): Long = ++value
    fun invalidate() { value++ }
    fun isCurrent(candidate: Long): Boolean = candidate == value
}

/**
 * Opt-in optical target preview. The transparent lower-right aperture reveals the native live-video inset.
 *
 * Captures a SurfaceFlinger present-fence signal for each target transition on API 35+ when available. If the
 * device cannot provide a valid fence, the same run falls back to the HWUI frame-commit proxy. Native code refuses
 * to mix timestamp sources in one run. The target uses moderate grey levels on a neutral-grey field to avoid
 * full-screen black/white flashes and reduce glare/reflection sensitivity.
 */
internal class OpticalLatencyOverlay(
    context: Context,
    private val onStartMeasurement: (OpticalRoiAlignment.Bounds) -> Boolean,
    private val onAbortMeasurement: () -> Unit,
    private val onFinishMeasurement: () -> String,
    private val onExit: () -> Unit,
    private val onFrameCommit: (white: Boolean, frameTimeNs: Long, presentationTimeNs: Long, presentFence: Boolean) -> Unit,
) : FrameLayout(context) {
    private val target = TargetView(context, onFrameCommit, ::completeRun, ::handleRunError)
    private val instructions = "OPTICAL LOOPBACK TEST\nThe central target alternates between dark and light grey (not black/white); the rest of the screen stays neutral grey. This avoids full-screen flashes and reduces glare from a bright white field or reflections in a black screen. Do not use if photosensitive; stop at any time.\nPoint the camera at the scene containing the display. The surrounding room may remain visible; the target does not need to fill the camera view. Keep the camera still and ensure the target is visible. The lower-right live-video inset is masked from the target.\n\nFirst run automatically locates the changing target region within the decoded camera image. Each phase is bounded to 112 presented transitions. First-change timing is line-quantized; full-frame completion requires two adjacent opposite-parity fields. API 35+ uses a valid SurfaceFlinger present fence when available and falls back to an explicitly labelled HWUI frame-commit proxy if the fence is unavailable."
    private var captureSummary = "Decoder telemetry: waiting for decoded raster rows."
    @Volatile private var generation: Pair<Long, Long>? = null
    private var rowsSeen = 0L
    private var synchronizedRows = 0L
    private var validPixelRows = 0L
    private var timestampedRows = 0L
    private var frameCommits = 0L
    private var presentFenceCommits = 0L
    private var commitProxyCommits = 0L
    private var presentationDrops = 0L
    @Volatile private var aligning = false
    @Volatile private var alignment = OpticalRoiAlignment()
    @Volatile private var alignedBounds: OpticalRoiAlignment.Bounds? = null
    @Volatile private var resultDisplayed = false
    private var lastResultUsedPresentFence: Boolean? = null
    private val status = TextView(context).apply {
        text = "$instructions\n\n$captureSummary"
        setTextColor(Color.WHITE)
        textSize = 14f
        setPadding(dp(16), dp(12), dp(16), dp(12))
        setBackgroundColor(0xCC101418.toInt())
    }
    private val start = TextView(context).apply {
        text = "Start"
        textSize = 15f
        setTextColor(Skin.ON_LIGHT)
        gravity = android.view.Gravity.CENTER
        setPadding(dp(18), dp(12), dp(18), dp(12))
        background = rounded(Skin.ACCENT, dp(18f))
        isClickable = true
        isFocusable = true
        setOnClickListener {
            if (target.isRunning) {
                stopCurrentRun()
                return@setOnClickListener
            }
            resultDisplayed = false
            val previousBounds = alignedBounds
            if (previousBounds != null) {
                // Repeated samples in this overlay session must reuse the calibrated ROI and
                // the same native accumulator. Re-opening the diagnostic performs a new alignment.
                if (!onStartMeasurement(previousBounds)) {
                    captureSummary = "The measurement could not restart with the previously aligned ROI."
                    status.text = "$instructions\n\n$captureSummary"
                    return@setOnClickListener
                }
                captureSummary = "Running another sample with aligned rows ${previousBounds.rowBegin}–${previousBounds.rowEnd - 1}, bins ${previousBounds.binBegin}–${previousBounds.binEnd - 1}. Keep the camera still."
                setRunUi(active = true)
                rate.isEnabled = false
                rate.alpha = 0.65f
                target.startSequence()
                text = "Stop"
                background = rounded(Skin.ERROR, dp(18f))
                setTextColor(Color.WHITE)
                isEnabled = true
                alpha = 1f
                return@setOnClickListener
            }
            alignment = OpticalRoiAlignment()
            aligning = true
            captureSummary = "Aligning: locating the grey target in the camera image. Keep the camera steady; surrounding room may remain visible."
            setRunUi(active = true)
            rate.isEnabled = false
            rate.alpha = 0.65f
            target.startSequence()
            text = "Stop"
            background = rounded(Skin.ERROR, dp(18f))
            setTextColor(Color.WHITE)
            isEnabled = true
            alpha = 1f
        }
    }
    private var slowRate = false
    private val exit = TextView(context).apply {
        text = "Exit test"
        textSize = 14f
        setTextColor(Color.WHITE)
        gravity = android.view.Gravity.CENTER
        setPadding(dp(14), dp(10), dp(14), dp(10))
        background = rounded(0xCC303840.toInt(), dp(16f))
        isClickable = true
        isFocusable = true
        setOnClickListener {
            target.stopSequence()
            onAbortMeasurement()
            onExit()
        }
    }
    private val rate = TextView(context).apply {
        text = "Rate: Standard (≤8 changes/s)"
        textSize = 14f
        setTextColor(Color.WHITE)
        gravity = android.view.Gravity.CENTER
        setPadding(dp(14), dp(10), dp(14), dp(10))
        setBackgroundColor(0xCC303840.toInt())
        isClickable = true
        isFocusable = true
        setOnClickListener {
            if (!isEnabled) return@setOnClickListener
            slowRate = !slowRate
            target.setSlowRate(slowRate)
            text = if (slowRate) "Rate: Slow (≤4 changes/s)" else "Rate: Standard (≤8 changes/s)"
        }
    }
    init {
        isClickable = true
        addView(target, LayoutParams(-1, -1))
        addView(status, LayoutParams(-1, -2, android.view.Gravity.TOP))
        addView(start, LayoutParams(-2, -2, android.view.Gravity.BOTTOM or android.view.Gravity.START)
            .apply { leftMargin = dp(16); bottomMargin = dp(18) })
        addView(rate, LayoutParams(-2, -2, android.view.Gravity.BOTTOM or android.view.Gravity.CENTER_HORIZONTAL)
            .apply { bottomMargin = dp(18) })
        addView(exit, LayoutParams(-2, -2, android.view.Gravity.TOP or android.view.Gravity.END)
            .apply { topMargin = dp(16); rightMargin = dp(16) })
    }

    private fun setRunUi(active: Boolean) {
        status.visibility = if (active) GONE else VISIBLE
        start.visibility = if (active) GONE else VISIBLE
        rate.visibility = if (active) GONE else VISIBLE
        exit.text = if (active) "Cancel" else "Exit test"
    }

    private fun showRunResult(message: String) {
        captureSummary = message
        status.text = message
        setRunUi(active = false)
    }

    private fun handleRunError(message: String) {
        aligning = false
        resultDisplayed = true // keep telemetry refreshes from overwriting the actionable failure
        // Discard any partial native run so retries cannot inherit stale transitions or ROI data.
        onAbortMeasurement()
        captureSummary = message
        // TargetView dispatches all failures on the main looper (its handler, Choreographer,
        // and SurfaceControl executor are main-thread bound). Update synchronously so a detached
        // View.post queue cannot swallow the only actionable failure message.
        if (isAttachedToWindow) {
            showRunResult("Test failed\n\n$captureSummary")
        }
        start.text = if (alignedBounds == null) "Retry ROI alignment" else "Retry measurement"
        start.background = rounded(Skin.ACCENT, dp(18f))
        start.setTextColor(Skin.ON_LIGHT)
        start.isEnabled = true
        start.alpha = 1f
        rate.isEnabled = true
        rate.alpha = 1f
    }

    private fun completeRun(usedPresentFence: Boolean) {
        if (aligning) {
            aligning = false
            val bounds = alignment.detect()
            if (bounds == null) {
                captureSummary = "ROI alignment failed: no distinct target region was found in the decoded camera image. Keep the target visible, improve focus/contrast, hold the camera steady and retry."
                status.post { if (isAttachedToWindow) showRunResult("ROI alignment failed\n\n$captureSummary") }
                start.text = "Retry ROI alignment"
                start.background = rounded(Skin.ACCENT, dp(18f))
                start.setTextColor(Skin.ON_LIGHT)
                start.isEnabled = true
                start.alpha = 1f
                rate.isEnabled = true
                rate.alpha = 1f
                return
            }
            if (!onStartMeasurement(bounds)) {
                captureSummary = "ROI alignment found rows ${bounds.rowBegin}–${bounds.rowEnd - 1}, bins ${bounds.binBegin}–${bounds.binEnd - 1}, but the native measurement could not start."
                status.post { if (isAttachedToWindow) showRunResult(captureSummary) }
                start.text = "Retry ROI alignment"
                start.background = rounded(Skin.ACCENT, dp(18f))
                start.setTextColor(Skin.ON_LIGHT)
                start.isEnabled = true
                start.alpha = 1f
                rate.isEnabled = true
                rate.alpha = 1f
                return
            }
            alignedBounds = bounds
            captureSummary = "ROI aligned: field rows ${bounds.rowBegin}–${bounds.rowEnd - 1}, luma bins ${bounds.binBegin}–${bounds.binEnd - 1}. Starting measurement sequence; keep the camera still."
            status.visibility = GONE
            rate.isEnabled = false
            rate.alpha = 0.65f
            target.startSequence()
            start.text = "Stop"
            start.background = rounded(Skin.ERROR, dp(18f))
            start.setTextColor(Color.WHITE)
            start.isEnabled = true
            start.alpha = 1f
            return
        }
        resultDisplayed = true
        lastResultUsedPresentFence = usedPresentFence
        val result = try { JSONObject(onFinishMeasurement()) } catch (_: Exception) { JSONObject() }
        val first = result.optJSONObject("firstChangedRow")
        val full = result.optJSONObject("fullFrame")
        val stats = result.optJSONObject("stats")
        val firstObserved = stats?.optInt("firstObservations") ?: 0
        val fullObserved = stats?.optInt("fullObservations") ?: 0
        fun metric(label: String, value: JSONObject?, observations: Int): String {
            if (value == null || !value.optBoolean("valid")) {
                val reason = when {
                    value?.optBoolean("ambiguous") == true -> "ambiguous sequence correlation"
                    observations < 32 -> "only $observations valid observations; at least 32 are required"
                    else -> "correlation agreement or peak separation below threshold"
                }
                return "$label: unavailable — $reason"
            }
            val quality = "agreement %.1f%%, peak margin %.3f".format(
                value.optDouble("agreement") * 100.0, value.optDouble("peakMargin"))
            val acceptedRuns = value.optInt("samples")
            val dispersion = if (acceptedRuns >= 2)
                "MAD %.1f ms, 95%% robust spread %.1f ms".format(
                    value.optDouble("madMs"), value.optDouble("spread95Ms"))
            else "MAD / spread unavailable (one accepted run)"
            return "$label: %.1f ms median, $dispersion, n=$acceptedRuns accepted runs; $quality"
                .format(value.optDouble("medianMs"))
        }
        val accepted = result.optBoolean("accepted")
        val completed = result.optInt("completedRuns")
        val failureReasons = buildList {
            if ((stats?.optInt("linesIn") ?: 0) == 0) add("no decoded video rows reached the measurement")
            if ((stats?.optInt("transitionsRecorded") ?: 0) < 2) add("fewer than two valid display presentation timestamps were recorded")
            if ((stats?.optInt("transitionsRejected") ?: 0) > 0) add("one or more presentation timestamps were rejected (ordering or timestamp-source mismatch)")
            if ((stats?.optInt("invalidatedRuns") ?: 0) > 0) add("the video source or decoder restarted during the run")
            if ((stats?.optLong("lineQueueDrops") ?: 0L) > 0L) add("decoder telemetry dropped ${stats?.optLong("lineQueueDrops")} rows; repeat the test with lower device load")
            if (first?.optBoolean("valid") != true && firstObserved < 32) add("first-change path collected $firstObserved/32 valid observations")
            if (full?.optBoolean("valid") != true && fullObserved < 32) add("full-frame path collected $fullObserved/32 valid observations")
            if (isEmpty()) add("the optical sequence did not produce a unique correlation peak")
        }
        captureSummary = buildString {
            append(if (accepted) "Run accepted ($completed completed).\n" else "Run rejected. " + failureReasons.joinToString("; ") + ".\n")
            append(metric("First changed row (line-quantized)", first, firstObserved)).append('\n')
            append(metric("Full frame (two opposite-parity fields)", full, fullObserved)).append('\n')
            val timestampSource = if (lastResultUsedPresentFence == true)
                "SurfaceFlinger present-fence timestamp (compositor presentation proxy)"
            else "HWUI frame-commit proxy"
            append("Aligned ROI: rows ${alignedBounds?.rowBegin}–${(alignedBounds?.rowEnd ?: 1) - 1}, bins ${alignedBounds?.binBegin}–${(alignedBounds?.binEnd ?: 1) - 1}. Timestamp: $timestampSource; not a direct panel-pixel photodiode measurement. Scope: optical loopback.")
        }
        status.post { if (isAttachedToWindow) showRunResult(captureSummary) }
        start.text = "Run another sample"
        start.background = rounded(Skin.ACCENT, dp(18f))
        start.setTextColor(Skin.ON_LIGHT)
        start.isEnabled = true
        start.alpha = 1f
        rate.isEnabled = true
        rate.alpha = 1f
    }

    private fun stopCurrentRun() {
        val usedPresentFence = target.stopSequence()
        if (aligning) {
            aligning = false
            alignment = OpticalRoiAlignment()
            handleRunError("ROI alignment stopped by user. No measurement was started; retry alignment when the camera is steady.")
        } else {
            completeRun(usedPresentFence)
        }
    }

    /** Update bounded decoder telemetry; never infer a result from telemetry counts alone. */
    fun updateCapture(json: String) {
        val root = JSONObject(json)
        var roiInvalidated = false
        val rows = root.optJSONArray("rows")
        if (rows != null) {
            for (i in 0 until rows.length()) {
                val row = rows.optJSONObject(i) ?: continue
                val key = row.optLong("streamGeneration") to row.optLong("decoderGeneration")
                if (generation != key) {
                    val hadGeneration = generation != null
                    generation = key
                    // Never combine calibration evidence across a USB/source/decoder restart.
                    if (aligning) {
                        alignment = OpticalRoiAlignment()
                    } else if (hadGeneration && alignedBounds != null) {
                        // A previously calibrated field-local ROI may no longer describe the
                        // restarted decoder. Abort any in-flight sample and require alignment again.
                        alignedBounds = null
                        resultDisplayed = false
                        roiInvalidated = true
                        start.post {
                            // Run on the UI thread: a user may immediately request re-alignment
                            // after the ROI is invalidated. Abort the old run before that new
                            // calibration can finish and create a replacement native session.
                            onAbortMeasurement()
                            if (isAttachedToWindow && !aligning && alignedBounds == null) {
                                target.stopSequence()
                                captureSummary = "The video source or decoder restarted. The previous ROI is no longer trusted; align the camera again."
                                showRunResult("Video source changed\n\n$captureSummary")
                                start.text = "Align camera ROI"
                                start.isEnabled = true
                                start.alpha = 1f
                            }
                        }
                    }
                    rowsSeen = 0
                    synchronizedRows = 0
                    validPixelRows = 0
                    timestampedRows = 0
                }
                val flags = row.optInt("flags")
                if (aligning && (flags and 0x76) == 0x76 && (flags and 0x08) == 0 &&
                    row.optInt("fieldParity", -1) in 0..1) {
                    val lumaJson = row.optJSONArray("luma")
                    if (lumaJson != null && lumaJson.length() == OpticalRoiAlignment.BINS) {
                        val luma = IntArray(OpticalRoiAlignment.BINS) { bin -> lumaJson.optInt(bin, -1) }
                        if (luma.all { it in 0..255 }) alignment.add(row.optInt("row", -1), luma)
                    }
                }
                rowsSeen++
                if ((flags and 0x04) != 0 && (flags and 0x08) == 0) synchronizedRows++
                if ((flags and 0x10) != 0) validPixelRows++
                if ((flags and 0x60) == 0x60) timestampedRows++
            }
        }
        val presentations = root.optJSONArray("presentations")
        if (presentations != null) {
            frameCommits += presentations.length()
            for (i in 0 until presentations.length()) {
                if (presentations.optJSONObject(i)?.optBoolean("presentFence") == true) presentFenceCommits++
                else commitProxyCommits++
            }
        }
        presentationDrops = root.optLong("presentationDrops")
        val dropped = root.optLong("dropped")
        if (roiInvalidated) return
        if (aligning) {
            captureSummary = "ROI alignment in progress: ${rowsSeen} decoded rows sampled; wait for the alternating target sequence to finish."
            val summary = "$instructions\n\n$captureSummary"
            status.post { if (isAttachedToWindow && aligning) status.text = summary }
            return
        }
        captureSummary = "Decoder raster telemetry (all lines, 32 horizontal bins): $rowsSeen rows; " +
            "$synchronizedRows sync-locked; $validPixelRows with valid pixels; " +
            "$timestampedRows with both decoder timestamps; $dropped decoder drops. " +
            "$frameCommits target frame commits ($presentFenceCommits present fences, $commitProxyCommits commit proxies); $presentationDrops commit-queue drops. " +
            "Timestamp source is kept consistent within each run; start a bounded run to calculate an optical-loopback estimate."
        val summary = "$instructions\n\n$captureSummary"
        status.post { if (isAttachedToWindow && !resultDisplayed && !target.isRunning) status.text = summary }
    }

    fun updateCaptureError() {
        captureSummary = "Decoder telemetry unavailable; no latency result is produced."
        status.post { if (isAttachedToWindow && !target.isRunning) showRunResult("Decoder error\n\n$captureSummary") }
    }

    fun stopSequence() { target.stopSequence() }

    private fun dp(value: Int) = (value * resources.displayMetrics.density + 0.5f).toInt()

    private class TargetView(
        context: Context,
        private val onFrameCommit: (Boolean, Long, Long, Boolean) -> Unit,
        private val onRunComplete: (usedPresentFence: Boolean) -> Unit,
        private val onRunError: (String) -> Unit,
    ) : View(context) {
        private val handler = Handler(Looper.getMainLooper())
        private val paint = Paint(Paint.ANTI_ALIAS_FLAG)
        private val clear = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            xfermode = PorterDuffXfermode(PorterDuff.Mode.CLEAR)
        }
        private val inset = RectF()
        private val targetRect = RectF()
        private var white = false
        private var running = false
        val isRunning: Boolean get() = running
        private var slowRate = false
        private var rng = 0x6D2B79F5
        private var acceptedTransitions = 0
        private val callbackGeneration = OpticalCallbackGeneration()
        private var activeGeneration = 0L
        private var nextTransitionId = 0L
        private var pendingTransitionId = 0L
        private var sequencePresentFence: Boolean? = null
        private var pendingSurfaceTransaction: SurfaceControl.Transaction? = null
        private val transitionWatchdog = Runnable {
            if (running && pendingTransitionId != 0L) {
                failRun("Presentation callback timed out. No latency result was produced; check display acceleration and retry.")
            }
        }
        // Some devices/test environments never dispatch the first Choreographer or frame-commit
        // callback. Bound that startup phase too; otherwise the UI can remain in "Aligning" forever.
        private val startupWatchdog = Runnable {
            if (running && acceptedTransitions == 0 && pendingTransitionId == 0L) {
                failRun("The display did not deliver an initial presentation callback. No latency result was produced; check hardware acceleration and retry.")
            }
        }
        private val requiredTransitions = 112
        private val transition = object : Runnable {
            override fun run() {
                if (!running || !isAttachedToWindow) return
                if (!isHardwareAccelerated) {
                    failRun("The optical target requires Android hardware acceleration. No latency result was produced.")
                    return
                }
                // Change state on a display-vsync callback, then timestamp the HW-renderer frame commit.
                val callbackRunGeneration = activeGeneration
                Choreographer.getInstance().postFrameCallback { frameTimeNs ->
                    if (!running || !isAttachedToWindow || !callbackGeneration.isCurrent(callbackRunGeneration)) return@postFrameCallback
                    // Match OpticalTransitionSequence::next(): one xorshift draw for the
                    // dwell, then a second draw for the next state. Keep unsigned modulo
                    // semantics identical to the native uint32_t implementation.
                    val holdRandom = nextRandom()
                    val baseHoldMs = 125L + ((holdRandom.toLong() and 0xffffffffL) % 73L)
                    val holdMs = if (slowRate) baseHoldMs * 2L else baseHoldMs
                    val nextWhite = (nextRandom() and 1) != 0
                    if (nextWhite == white) {
                        scheduleNext(holdMs) // same-state dwell: no display transition to timestamp
                        return@postFrameCallback
                    }
                    white = nextWhite
                    val committedState = white
                    // minSdk is 29: registerFrameCommitCallback is available on every supported device.
                    val transitionId = ++nextTransitionId
                    pendingTransitionId = transitionId
                    handler.removeCallbacks(transitionWatchdog)
                    handler.postDelayed(transitionWatchdog, 2_000L)
                    fun accepted(presentationTimeNs: Long, presentFence: Boolean) {
                        if (!running || !isAttachedToWindow || !callbackGeneration.isCurrent(callbackRunGeneration) || pendingTransitionId != transitionId) return
                        pendingTransitionId = 0L
                        handler.removeCallbacks(transitionWatchdog)
                        if (sequencePresentFence != null && sequencePresentFence != presentFence) {
                            failRun("Display presentation timestamp source changed during this run. The mixed-source sample was discarded; retry the measurement.")
                            return
                        }
                        sequencePresentFence = presentFence
                        handler.removeCallbacks(startupWatchdog)
                        onFrameCommit(committedState, frameTimeNs, presentationTimeNs, presentFence)
                        acceptedTransitions++
                        if (acceptedTransitions >= requiredTransitions) {
                            running = false
                            onRunComplete(sequencePresentFence == true)
                        } else scheduleNext(holdMs)
                    }

                    // API 35 exposes a SurfaceFlinger transaction-completed callback and present
                    // fence. Apply a no-op transaction atomically with this View hierarchy draw:
                    // its fence signal is the compositor presentation time for the target frame.
                    // If the device/API cannot provide a valid fence, retain the explicit HWUI
                    // commit proxy. Native code rejects runs that mix the two timestamp sources.
                    if (Build.VERSION.SDK_INT >= 35) {
                        val root = rootSurfaceControl
                        if (root != null) {
                            val transaction = SurfaceControl.Transaction()
                            transaction.addTransactionCompletedListener(context.mainExecutor) { stats ->
                                val fence = stats.presentFence
                                val presentNs = try {
                                    if (fence.isValid) fence.signalTime else -1L
                                } catch (_: Exception) {
                                    -1L
                                } finally {
                                    fence.close()
                                    if (pendingSurfaceTransaction === transaction) {
                                        pendingSurfaceTransaction = null
                                        transaction.close()
                                    }
                                }
                                if (!callbackGeneration.isCurrent(callbackRunGeneration) || !running || !isAttachedToWindow) return@addTransactionCompletedListener
                                // Fence APIs use Long.MAX_VALUE for a still-pending signal time.
                                // Treat that sentinel as unavailable rather than a real monotonic timestamp.
                                if (presentNs > 0L && presentNs < Long.MAX_VALUE) {
                                    accepted(presentNs, true)
                                } else {
                                    // A transaction-completion callback timestamp is not an HWUI
                                    // frame-commit timestamp. Never relabel callback dispatch time
                                    // as a presentation proxy when the fence is unavailable.
                                    // Fence completion is available, but this device did not expose a usable
                                    // presentation timestamp. Do not fail after the first visible transition:
                                    // obtain a real HWUI frame-commit callback on a subsequent draw instead.
                                    viewTreeObserver.registerFrameCommitCallback {
                                        if (!running || !isAttachedToWindow || !callbackGeneration.isCurrent(callbackRunGeneration)) return@registerFrameCommitCallback
                                        accepted(System.nanoTime(), false)
                                    }
                                    postInvalidateOnAnimation()
                                }
                            }
                            pendingSurfaceTransaction = transaction
                            if (root.applyTransactionOnDraw(transaction)) {
                                postInvalidateOnAnimation()
                                return@postFrameCallback
                            }
                            closePendingSurfaceTransaction()
                        }
                    }

                    viewTreeObserver.registerFrameCommitCallback {
                        if (!running || !isAttachedToWindow || !callbackGeneration.isCurrent(callbackRunGeneration)) return@registerFrameCommitCallback
                        accepted(System.nanoTime(), false)
                    }
                    postInvalidateOnAnimation()
                }
            }
        }

        private fun nextRandom(): Int {
            rng = rng xor (rng shl 13)
            rng = rng xor (rng ushr 17)
            rng = rng xor (rng shl 5)
            return rng
        }

        private fun scheduleNext(holdMs: Long) {
            if (running) handler.postDelayed(transition, holdMs)
        }

        fun setSlowRate(slow: Boolean) {
            if (!running) slowRate = slow
        }

        fun startSequence() {
            if (running) return
            running = true
            activeGeneration = callbackGeneration.begin()
            pendingTransitionId = 0L
            sequencePresentFence = null
            handler.removeCallbacks(transitionWatchdog)
            handler.removeCallbacks(startupWatchdog)
            handler.postDelayed(startupWatchdog, 2_000L)
            rng = 0x6D2B79F5
            white = false
            invalidate()
            acceptedTransitions = 0
            handler.removeCallbacks(transition)
            handler.postDelayed(transition, 350L)
        }

        private fun closePendingSurfaceTransaction() {
            val transaction = pendingSurfaceTransaction ?: return
            pendingSurfaceTransaction = null
            transaction.close()
        }

        private fun failRun(message: String) {
            if (!running) return
            running = false
            callbackGeneration.invalidate()
            closePendingSurfaceTransaction()
            pendingTransitionId = 0L
            handler.removeCallbacks(transition)
            handler.removeCallbacks(transitionWatchdog)
            handler.removeCallbacks(startupWatchdog)
            onRunError(message)
        }

        fun stopSequence(): Boolean {
            val usedPresentFence = sequencePresentFence == true
            running = false
            callbackGeneration.invalidate()
            closePendingSurfaceTransaction()
            pendingTransitionId = 0L
            handler.removeCallbacks(transition)
            handler.removeCallbacks(transitionWatchdog)
            handler.removeCallbacks(startupWatchdog)
            white = false
            invalidate()
            return usedPresentFence
        }

        override fun onDraw(canvas: Canvas) {
            super.onDraw(canvas)
            val w = width.toFloat()
            val h = height.toFloat()
            // Isolate CLEAR to this view's layer so the native SurfaceView remains visible through the inset.
            val layer = canvas.saveLayer(0f, 0f, w, h, null)
            canvas.drawColor(Color.rgb(128, 128, 128))
            // Only the central target changes state. A neutral-grey surround avoids the
            // full-screen luminance step that caused a visible flash and reflected ambient objects.
            targetRect.set(w * 0.12f, h * 0.12f, w * 0.78f, h * 0.78f)
            paint.style = Paint.Style.FILL
            paint.color = if (white) Color.rgb(184, 184, 184) else Color.rgb(72, 72, 72)
            canvas.drawRoundRect(targetRect, dp(12).toFloat(), dp(12).toFloat(), paint)
            val iw = min(w * 0.30f, h * 0.46f)
            val ih = iw * 9f / 16f
            val margin = dp(16)
            inset.set(w - margin - iw, h - margin - ih, w - margin, h - margin)
            canvas.drawRoundRect(inset, dp(8).toFloat(), dp(8).toFloat(), clear)
            canvas.restoreToCount(layer)

            paint.style = Paint.Style.STROKE
            paint.strokeWidth = dp(3).toFloat()
            paint.color = Color.WHITE
            canvas.drawRoundRect(inset, dp(8).toFloat(), dp(8).toFloat(), paint)
            paint.style = Paint.Style.FILL
            paint.color = Color.WHITE
        }

        private fun dp(value: Int) = (value * resources.displayMetrics.density + 0.5f).toInt()
    }
}