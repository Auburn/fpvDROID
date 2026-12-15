package com.fpvdroid.app

import org.json.JSONArray
import org.json.JSONException
import org.json.JSONObject
import java.util.ArrayDeque

/**
 * Bounded recent-history recorder for support diagnostics.
 *
 * Samples retain the native status and latency JSON verbatim as structured objects. The
 * recorder uses elapsedRealtimeNanos so timestamps remain monotonic across wall-clock changes.
 * It never performs file I/O and is safe to call from the status polling thread.
 */
internal class DiagnosticsCapture(
    private val windowNanos: Long = WINDOW_NANOS,
    private val maxSamples: Int = MAX_SAMPLES,
) {
    private data class Sample(val elapsedRealtimeNanos: Long, val status: String, val latency: String)
    private val samples = ArrayDeque<Sample>(maxSamples)
    private var lastTimestampNanos = Long.MIN_VALUE

    init {
        require(windowNanos > 0)
        require(maxSamples >= 2)
    }

    @Synchronized
    fun record(elapsedRealtimeNanos: Long, statusJson: String, latencyJson: String): Boolean {
        if (elapsedRealtimeNanos < 0) return false
        val status = try { JSONObject(statusJson) } catch (_: JSONException) { return false }
        val latency = try { JSONObject(latencyJson) } catch (_: JSONException) { return false }
        // A monotonic-clock reset or source restart must not create a negative-duration capture.
        if (lastTimestampNanos != Long.MIN_VALUE && elapsedRealtimeNanos < lastTimestampNanos) {
            samples.clear()
        }
        lastTimestampNanos = elapsedRealtimeNanos
        samples.addLast(Sample(elapsedRealtimeNanos, status.toString(), latency.toString()))
        val oldest = (elapsedRealtimeNanos - windowNanos).coerceAtLeast(0L)
        while (samples.isNotEmpty() &&
            (samples.first().elapsedRealtimeNanos < oldest || samples.size > maxSamples)) {
            samples.removeFirst()
        }
        return true
    }

    @Synchronized
    fun exportJson(nowElapsedRealtimeNanos: Long): String {
        val oldest = (nowElapsedRealtimeNanos - windowNanos).coerceAtLeast(0L)
        val selected = samples.filter {
            it.elapsedRealtimeNanos in oldest..nowElapsedRealtimeNanos
        }
        val rows = JSONArray()
        selected.forEach { sample ->
            rows.put(JSONObject()
                .put("elapsed_realtime_ns", sample.elapsedRealtimeNanos)
                .put("status", JSONObject(sample.status))
                .put("latency", JSONObject(sample.latency)))
        }
        val start = selected.firstOrNull()?.elapsedRealtimeNanos
        val end = selected.lastOrNull()?.elapsedRealtimeNanos
        return JSONObject()
            .put("schema", "fpvdroid.telemetry.v1")
            .put("clock", "Android SystemClock.elapsedRealtimeNanos (monotonic; nanoseconds)")
            .put("capture_window_ms", windowNanos / 1_000_000L)
            .put("sample_interval_target_ms", 250)
            .put("sample_count", selected.size)
            .put("start_elapsed_realtime_ns", start ?: JSONObject.NULL)
            .put("end_elapsed_realtime_ns", end ?: JSONObject.NULL)
            .put("samples", rows)
            .toString(2)
    }

    @Synchronized
    fun sampleCount(): Int = samples.size

    companion object {
        const val WINDOW_NANOS = 10_000_000_000L
        const val MAX_SAMPLES = 48
    }
}
