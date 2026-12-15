package com.fpvdroid.app

import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35])
class DiagnosticsCaptureTest {
    @Test
    fun exportContainsOnlyTimestampedSamplesFromLastTenSeconds() {
        val capture = DiagnosticsCapture()
        for (i in 0..48) {
            val t = i * 250_000_000L
            assertTrue(capture.record(t, """{"fusion":{"pair_rejections":$i}}""", """{"refresh_hz":60}"""))
        }
        val export = JSONObject(capture.exportJson(12_000_000_000L))
        assertEquals("fpvdroid.telemetry.v1", export.getString("schema"))
        assertEquals(10_000L, export.getLong("capture_window_ms"))
        assertEquals(export.getInt("sample_count"), export.getJSONArray("samples").length())
        val rows = export.getJSONArray("samples")
        assertEquals(41, rows.length())
        assertEquals(2_000_000_000L, rows.getJSONObject(0).getLong("elapsed_realtime_ns"))
        assertEquals(48L, rows.getJSONObject(rows.length() - 1).getJSONObject("status")
            .getJSONObject("fusion").getLong("pair_rejections"))
    }

    @Test
    fun rejectsMalformedJsonWithoutRecordingIt() {
        val capture = DiagnosticsCapture()
        assertFalse(capture.record(1, "not json", "{}"))
        assertEquals(0, capture.sampleCount())
    }

    @Test
    fun timestampRegressionStartsANewCaptureEpoch() {
        val capture = DiagnosticsCapture()
        assertTrue(capture.record(2_000, """{"mode":"watch"}""", "{}"))
        assertTrue(capture.record(1_000, """{"mode":"idle"}""", "{}"))
        val rows = JSONObject(capture.exportJson(1_000)).getJSONArray("samples")
        assertEquals(1, rows.length())
        assertEquals("idle", rows.getJSONObject(0).getJSONObject("status").getString("mode"))
    }

    @Test
    fun sampleCapacityIsBounded() {
        val capture = DiagnosticsCapture(windowNanos = 100_000, maxSamples = 3)
        for (i in 1L..8L) capture.record(i, """{"n":$i}""", "{}")
        assertEquals(3, capture.sampleCount())
    }
}
