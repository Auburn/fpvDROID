package com.fpvdroid.app

import android.content.Context
import android.view.Choreographer
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.PorterDuff
import android.graphics.PorterDuffXfermode
import android.graphics.RectF
import android.os.Handler
import android.os.Looper
import org.json.JSONObject
import android.view.View
import android.widget.FrameLayout
import android.widget.TextView
import kotlin.math.min

/**
 * Opt-in optical target preview. The transparent lower-right aperture reveals the native live-video inset.
 *
 * Captures Android hardware-renderer frame commits for each target transition. A commit is not proof of panel
 * scanout; it is the closest timestamp exposed by this View API and is labelled accordingly.
 */
internal class OpticalLatencyOverlay(
    context: Context,
    private val onStop: () -> Unit,
    private val onFrameCommit: (white: Boolean, frameTimeNs: Long, commitTimeNs: Long) -> Unit,
) : FrameLayout(context) {
    private val target = TargetView(context, onFrameCommit)
    private val instructions = "OPTICAL LOOPBACK SETUP\nAim the FPV camera at the screen. Keep the target visible; avoid reflections and hold still.\n\nFrame-commit timestamps are captured. They are not actual panel scanout timestamps, so no latency result is reported yet."
    private var captureSummary = "Decoder telemetry: waiting for decoded raster rows."
    private var generation: Pair<Long, Long>? = null
    private var rowsSeen = 0L
    private var synchronizedRows = 0L
    private var validPixelRows = 0L
    private var timestampedRows = 0L
    private var frameCommits = 0L
    private var presentationDrops = 0L
    private val status = TextView(context).apply {
        text = "$instructions\n\n$captureSummary"
        setTextColor(Color.WHITE)
        textSize = 14f
        setPadding(dp(16), dp(12), dp(16), dp(12))
        setBackgroundColor(0xCC101418.toInt())
    }
    private val start = TextView(context).apply {
        text = "Run target preview"
        textSize = 15f
        setTextColor(Color.BLACK)
        gravity = android.view.Gravity.CENTER
        setPadding(dp(18), dp(12), dp(18), dp(12))
        setBackgroundColor(Color.WHITE)
        isClickable = true
        isFocusable = true
        setOnClickListener {
            target.startSequence()
            text = "Target sequence running"
            isEnabled = false
            alpha = 0.65f
        }
    }
    private val stop = TextView(context).apply {
        text = "Stop"
        textSize = 15f
        setTextColor(Color.WHITE)
        gravity = android.view.Gravity.CENTER
        setPadding(dp(22), dp(12), dp(22), dp(12))
        setBackgroundColor(0xCC9B2525.toInt())
        isClickable = true
        isFocusable = true
        setOnClickListener { onStop() }
    }

    init {
        isClickable = true
        addView(target, LayoutParams(-1, -1))
        addView(status, LayoutParams(-1, -2, android.view.Gravity.TOP))
        addView(start, LayoutParams(-2, -2, android.view.Gravity.BOTTOM or android.view.Gravity.START)
            .apply { leftMargin = dp(16); bottomMargin = dp(18) })
        addView(stop, LayoutParams(-2, -2, android.view.Gravity.BOTTOM or android.view.Gravity.END)
            .apply { rightMargin = dp(16); bottomMargin = dp(18) })
    }

    /** Update setup-only telemetry. This is deliberately not a latency or target-alignment result. */
    fun updateCapture(json: String) {
        val root = JSONObject(json)
        val rows = root.optJSONArray("rows")
        if (rows != null) {
            for (i in 0 until rows.length()) {
                val row = rows.optJSONObject(i) ?: continue
                val key = row.optLong("streamGeneration") to row.optLong("decoderGeneration")
                if (generation != key) {
                    generation = key
                    rowsSeen = 0
                    synchronizedRows = 0
                    validPixelRows = 0
                    timestampedRows = 0
                }
                val flags = row.optInt("flags")
                rowsSeen++
                if ((flags and 0x04) != 0 && (flags and 0x08) == 0) synchronizedRows++
                if ((flags and 0x10) != 0) validPixelRows++
                if ((flags and 0x60) == 0x60) timestampedRows++
            }
        }
        val presentations = root.optJSONArray("presentations")
        if (presentations != null) frameCommits += presentations.length()
        presentationDrops = root.optLong("presentationDrops")
        val dropped = root.optLong("dropped")
        captureSummary = "Decoder raster telemetry (all lines, 32 horizontal bins): $rowsSeen rows; " +
            "$synchronizedRows sync-locked; $validPixelRows with valid pixels; " +
            "$timestampedRows with both decoder timestamps; $dropped decoder drops. " +
            "$frameCommits target frame commits; $presentationDrops commit-queue drops. " +
            "Presentation timestamp: unavailable (HWUI frame-commit proxy only, not scanout), so no latency value is produced."
        val summary = "$instructions\n\n$captureSummary"
        status.post { if (isAttachedToWindow) status.text = summary }
    }

    fun updateCaptureError() {
        captureSummary = "Decoder telemetry unavailable; no latency result is produced."
        val summary = "$instructions\n\n$captureSummary"
        status.post { if (isAttachedToWindow) status.text = summary }
    }

    fun stopSequence() = target.stopSequence()

    private fun dp(value: Int) = (value * resources.displayMetrics.density + 0.5f).toInt()

    private class TargetView(context: Context, private val onFrameCommit: (Boolean, Long, Long) -> Unit) : View(context) {
        private val handler = Handler(Looper.getMainLooper())
        private val paint = Paint(Paint.ANTI_ALIAS_FLAG)
        private val clear = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            xfermode = PorterDuffXfermode(PorterDuff.Mode.CLEAR)
        }
        private val inset = RectF()
        private var white = true
        private var running = false
        private var rng = 0x6D2B79F5
        private val transition = object : Runnable {
            override fun run() {
                if (!running || !isAttachedToWindow || !isHardwareAccelerated) return
                // Change state on a display-vsync callback, then timestamp the HW-renderer frame commit.
                Choreographer.getInstance().postFrameCallback { frameTimeNs ->
                    if (!running || !isAttachedToWindow) return@postFrameCallback
                    rng = rng xor (rng shl 13)
                    rng = rng xor (rng ushr 17)
                    rng = rng xor (rng shl 5)
                    val nextWhite = (rng and 1) != 0
                    if (nextWhite == white) {
                        scheduleNext() // same-state PRBS dwell: no display transition to timestamp
                        return@postFrameCallback
                    }
                    white = nextWhite
                    val committedState = white
                    // minSdk is 29: registerFrameCommitCallback is available on every supported device.
                    viewTreeObserver.registerFrameCommitCallback {
                        if (!running || !isAttachedToWindow) return@registerFrameCommitCallback
                        // Timestamp immediately at the HWUI commit callback, before any UI/JNI work can add delay.
                        onFrameCommit(committedState, frameTimeNs, System.nanoTime())
                        scheduleNext()
                    }
                    postInvalidateOnAnimation()
                }
            }
        }

        private fun scheduleNext() {
            if (!running) return
            val holdMs = 300L + (((rng ushr 1) and 0x7f).toLong() % 151L)
            handler.postDelayed(transition, holdMs)
        }

        fun startSequence() {
            if (running) return
            running = true
            handler.removeCallbacks(transition)
            handler.postDelayed(transition, 350L)
        }

        fun stopSequence() {
            running = false
            handler.removeCallbacks(transition)
            white = true
            invalidate()
        }

        override fun onDraw(canvas: Canvas) {
            super.onDraw(canvas)
            val w = width.toFloat()
            val h = height.toFloat()
            // Isolate CLEAR to this view's layer so the native SurfaceView remains visible through the inset.
            val layer = canvas.saveLayer(0f, 0f, w, h, null)
            canvas.drawColor(if (white) Color.WHITE else Color.BLACK)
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
            paint.color = if (white) Color.BLACK else Color.WHITE
            paint.textSize = dp(16).toFloat()
            canvas.drawText(if (running) "PRBS target preview" else "Static target", dp(18).toFloat(),
                height - dp(86).toFloat(), paint)
        }

        private fun dp(value: Int) = (value * resources.displayMetrics.density + 0.5f).toInt()
    }
}
