package com.fpvdroid.app

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/**
 * The strip size test of the Signal tab's Developer options ([StripTest]): it closes the menu, tries each strip size in
 * turn, puts 32 lines back however it ends, and saves what it measured. Against the fake native side (the words for any
 * figures: StripReportTest; the native bench: kp_screen_tests).
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], qualifiers = AppHarness.PHONE, shadows = [RecordingUsbManager::class])
class StripTestScenariosTest : MenuScenarioSteps() {
    private val button get() = control(R.string.strip_test) as PillButton
    private val row get() = button.parent as SettingRow
    private val words get() = row.detailView.text.toString()

    /** Strips of 16 lines come soonest on this phone. */
    private fun bench(rows: Int): String {
        val p95 = when (rows) { 8 -> 4.6; 16 -> 4.1; 32 -> 5.0; else -> 7.9 }
        return """{"seconds":15.0,"presents":7200,"shown":0,"replaced":0,"unknown":0,"pictures":900,"top_ms":3.0,""" +
            """"top_p95_ms":5.0,"bottom_ms":1.0,"parts":7200,"part_ms":3.0,"part_p95_ms":$p95,"part_p99_ms":9.0,""" +
            """"part_worst_ms":15.0,"render_ms":0.8,"render_p95_ms":1.9,"swap_ms":0.2,"swap_p95_ms":0.4,"refresh_hz":120.0,"front":true}"""
    }

    /** Watching F2 with a picture, the Developer options open. */
    private fun watching(locked: Boolean = true) {
        running()
        fake.locked = locked
        fake.benchJson = ::bench
        advance(300)
        showTab(R.string.tab_signal)
        click(pill(R.string.dev_options))
        layOut()
        atStart = allSizes()
    }

    /** The strip sizes given the native side: all of them, and those since [watching] (the app gives one as it starts). */
    private fun allSizes() = fake.calls("setStripRows").map { it.args[0] }
    private var atStart = emptyList<Any?>()
    private fun sizes() = allSizes().drop(atStart.size)

    @Test
    fun `a run tries each size with the menu closed, then puts 32 back and saves what it found`() {
        watching()
        click(button)
        advance(300)
        assertFalse("the picture alone is measured", menuShowing)
        assertEquals(listOf(32), sizes())
        advanceUntil("the test over", 160_000, step = 250) { menuShowing }
        assertEquals(StripTest.ORDER + 32, sizes())
        waitUntil("the report saved") { advance(50); words.contains("\nSaved ") }
        val (name, saved) = folder.files.entries.single { it.key.startsWith("fpvdroid-strip-test-") }.toPair()
        assertTrue(name, name.matches(Regex("fpvdroid-strip-test-\\d{8}-\\d{6}\\.txt")))
        val text = saved.bytes.decodeToString()
        assertTrue(text, text.startsWith("fpvDROID strip test, "))
        assertEquals(words.substringBefore('\n'), text.lines()[1])
        assertTrue(words, words.startsWith("1 strip in 20 took over: 8 lines 4.6 ms, 16 lines 4.1 ms, 32 lines 5.0 ms, 64 lines 7.9 ms."))
        assertTrue(words, words.contains("Best here: 16 lines."))
        assertEquals(8, text.lines().count { it.startsWith("strips of ") })
        assertTrue(button.isEnabled)
    }

    @Test
    fun `opening the menu stops it and puts 32 lines back`() {
        watching()
        click(button)
        advanceUntil("the second size", 30_000) { sizes().size == 2 }
        @Suppress("DEPRECATION") activity.onBackPressed()
        advance(300)
        assertTrue(menuShowing)
        assertEquals(listOf(32, 16, 32), sizes())
        assertEquals(str(R.string.strip_test_menu), words)
        assertTrue(folder.files.keys.none { it.startsWith("fpvdroid-strip-test-") })
    }

    @Test
    fun `Strip size sets the strips from then on, and is kept`() {
        watching()
        val sizes = control(R.string.strip_size) as Segmented
        pick(sizes, 1, StripTest.SIZES.size)
        assertEquals(listOf(32), atStart)
        assertEquals(listOf(16), sizes())
        assertEquals(16, savedSettings().stripRows)
        pick(sizes, 3, StripTest.SIZES.size)
        assertEquals(listOf(16, 64), sizes())
        assertEquals(64, savedSettings().stripRows)
    }

    @Test
    fun `a run ends on the size Strip size has, not 32`() {
        savedSettings().stripRows = 16
        watching()
        assertEquals("set as the app starts", listOf(16), atStart)
        assertEquals(16, (control(R.string.strip_size) as Segmented).let { StripTest.SIZES[it.selected] })
        click(button)
        advanceUntil("the second size", 30_000) { sizes().size == 2 }
        @Suppress("DEPRECATION") activity.onBackPressed()
        advance(300)
        assertEquals(listOf(32, 16, 16), sizes())
    }

    @Test
    fun `without an analog picture there is nothing to measure`() {
        watching(locked = false)
        click(button)
        advance(300)
        assertTrue(menuShowing)
        assertEquals(str(R.string.strip_test_no_picture), words)
        assertEquals(emptyList<Any?>(), sizes())
    }

    @Test
    fun `with Vsync on the picture goes up whole, so it does not start`() {
        savedSettings().vsync = true
        watching()
        click(button)
        advance(300)
        assertTrue(menuShowing)
        assertEquals(str(R.string.strip_test_vsync), words)
        assertEquals(emptyList<Any?>(), sizes())
    }
}
