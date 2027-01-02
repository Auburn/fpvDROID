package com.fpvdroid.app

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/** What a strip test says of figures like these ([StripReport]): its sizes, its verdict and its file. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35])
class StripReportTest {
    private val setup = StripReport.Setup("NTSC", 40.0, "combine", "comb")

    /** A phase as Engine.latencyBench gives it: 15 s at 120 Hz, drawn straight to the screen unless said. */
    private fun phase(rows: Int, top: Double, part: Double, p95: Double, worst: Double = p95 * 2, front: Boolean = true,
                      hz: Double = 120.0, drops: Long = 0, noPictureS: Double = 0.0, thermal: Int = 0) = StripReport.Phase(rows,
        StripReport.Bench.parse("""{"seconds":15.0,"presents":${15 * 960 * 32 / rows},"shown":0,"replaced":3,"unknown":0,""" +
            """"pictures":900,"top_ms":$top,"top_p95_ms":${top + 2},"bottom_ms":1.0,"parts":${15 * 480 * 32 / rows},""" +
            """"part_ms":$part,"part_p95_ms":$p95,"part_p99_ms":${p95 + 3},"part_worst_ms":$worst,"render_ms":0.8,""" +
            """"render_p95_ms":1.9,"swap_ms":0.2,"swap_p95_ms":0.4,"refresh_hz":$hz,"front":$front}"""),
        40.0, drops, noPictureS, thermal)

    /** Each size early and late, as the test runs them. */
    private fun run(vararg bySize: Pair<Int, List<Double>>, also: (Int) -> StripReport.Phase? = { null }): StripReport {
        val figures = bySize.toMap()
        return StripReport(setup, StripTest.ORDER.map { rows ->
            also(rows) ?: figures.getValue(rows).let { (top, part, p95) -> phase(rows, top, part, p95) }
        })
    }

    @Test
    fun `smaller strips that come no later are best`() {
        val r = run(8 to listOf(2.0, 2.3, 4.6), 16 to listOf(2.2, 2.4, 4.1), 32 to listOf(3.1, 3.3, 5.0), 64 to listOf(5.0, 5.2, 7.9))
        assertEquals(16, r.best())
        val words = r.verdict()
        assertEquals("1 strip in 20 took over: 8 lines 4.6 ms, 16 lines 4.1 ms, 32 lines 5.0 ms, 64 lines 7.9 ms. " +
            "Top line against 32 lines: 8 lines 1.1 ms sooner, 16 lines 0.9 ms sooner, 64 lines 1.9 ms later. Best here: 16 lines.", words)
    }

    @Test
    fun `more strips that leave the drawing behind lose to the default`() {
        val r = run(8 to listOf(2.0, 2.6, 11.0), 16 to listOf(2.2, 2.6, 9.5), 32 to listOf(3.1, 3.3, 5.0), 64 to listOf(5.0, 5.2, 7.9))
        assertEquals(32, r.best())
        assertTrue(r.verdict().endsWith("No size beat 32 lines by 0.3 ms: keep the default."))
    }

    @Test
    fun `a difference within the noise keeps the default`() {
        val r = run(8 to listOf(2.0, 2.4, 4.9), 16 to listOf(2.2, 2.4, 4.85), 32 to listOf(3.1, 3.3, 5.0), 64 to listOf(5.0, 5.2, 7.9))
        assertEquals(32, r.best())
    }

    @Test
    fun `sizes are the mean of their phases`() {
        var n = 0
        val r = run(8 to listOf(1.8, 1.8, 4.5), 16 to listOf(2.0, 2.0, 4.0), 32 to listOf(3.0, 3.0, 5.0), 64 to listOf(5.0, 5.0, 8.0)) { rows ->
            // the second 16 is slower than the first: the phone warmed up
            if (rows == 16 && n++ == 1) phase(16, 2.0, 2.0, 6.0, worst = 30.0) else null
        }
        val s16 = r.sizes().first { it.rows == 16 }
        assertEquals(5.0, s16.partP95Ms, 1e-9)
        assertEquals(30.0, s16.partWorstMs, 1e-9)
        assertEquals(listOf(8, 16, 32, 64), r.sizes().map { it.rows })
        assertEquals(960.0 * 2, s16.presentsPerS, 1e-9)
    }

    @Test
    fun `what may have spoiled the figures is said`() {
        val r = run(8 to listOf(2.0, 2.3, 4.6), 16 to listOf(2.2, 2.4, 4.1), 32 to listOf(3.1, 3.3, 5.0), 64 to listOf(5.0, 5.2, 7.9)) { rows ->
            if (rows == 64) phase(64, 5.0, 5.2, 7.9, front = false, hz = 60.0, drops = 12, noPictureS = 1.5, thermal = 2) else null
        }
        val words = r.verdict()
        assertTrue(words, words.contains("The screen ran at 60 Hz: turn Smooth Display on and Battery Saver off"))
        assertTrue(words, words.contains("The phone got hot"))
        assertTrue(words, words.contains("The picture was lost for 3 s"))
        assertTrue(words, words.contains("24 blocks were dropped on the way."))
        // some phases were drawn straight to the screen: not said of them all
        assertTrue(words, !words.contains("compositor"))
    }

    @Test
    fun `nothing measured says so`() {
        val r = StripReport(setup, StripTest.ORDER.map { StripReport.Phase(it, StripReport.Bench.parse("{}"), 0.0, 0, 0.0, 0) })
        assertEquals(null, r.best())
        assertEquals("Nothing was measured: no strips reached the screen.", r.verdict())
        // and figures that are not JSON at all read as none
        assertEquals(0.0, StripReport.Bench.parse("not json").partP95Ms, 0.0)
    }

    @Test
    fun `the file has the verdict, the table and each phase`() {
        val r = run(8 to listOf(2.0, 2.3, 4.6), 16 to listOf(2.2, 2.4, 4.1), 32 to listOf(3.1, 3.3, 5.0), 64 to listOf(5.0, 5.2, 7.9))
        val text = r.text("Google Pixel 9a, Android 16 (API 36)", "SoC: Tensor G4", "1.3.0 abc1234", "battery 80%", "battery 78%")
        val lines = text.lines()
        assertTrue(lines[0].startsWith("fpvDROID strip test, "))
        assertEquals(r.verdict(), lines[1])
        assertTrue(text.contains("Watching: NTSC at 40 MS/s, diversity combine; picture filters: comb"))
        assertTrue(text.contains("Display: 120 to 120 Hz, drawn straight to the screen (front buffer)"))
        fun row(label: String, vararg cells: String) = label.padEnd(32) + cells.joinToString("") { it.padStart(12) }
        assertTrue(text, lines.contains(row("Strips of", "8 lines", "16 lines", "32 lines", "64 lines")))
        assertTrue(text, lines.contains(row("... 1 in 20 over", "4.6 ms", "4.1 ms", "5.0 ms", "7.9 ms")))
        assertEquals(8, lines.count { it.startsWith("strips of ") })
        assertEquals(8, lines.count { it.matches(Regex("""(8|16|32|64) \{"seconds".*""")) })
    }
}
