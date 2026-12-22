package com.fpvdroid.app

import android.view.ViewTreeObserver
import org.junit.Assert.assertEquals
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/**
 * What the menu costs while nothing changes. The status is read four times a second, the menu open or closed, and what
 * it says again must not be laid out or drawn again. Against the fake native side.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], qualifiers = AppHarness.PHONE, shadows = [RecordingUsbManager::class])
class MenuIdleScenariosTest : MenuScenarioSteps() {
    /** A second in which nothing changes, once every fade is over. */
    private fun assertAtRest(what: String) {
        advance(1000)
        var layouts = 0
        var frames = 0
        val laidOut = ViewTreeObserver.OnGlobalLayoutListener { layouts++ }
        val drawn = ViewTreeObserver.OnPreDrawListener { frames++; true }
        decor.viewTreeObserver.addOnGlobalLayoutListener(laidOut)
        decor.viewTreeObserver.addOnPreDrawListener(drawn)
        advance(1000)
        decor.viewTreeObserver.removeOnGlobalLayoutListener(laidOut)
        decor.viewTreeObserver.removeOnPreDrawListener(drawn)
        assertEquals("$what: layouts and frames in a second", "0 and 0", "$layouts and $frames")
    }

    private fun assertEachTabAtRest(what: String, tabs: List<Tab> = Tab.entries) {
        for (t in tabs) {
            showTab(t.title)
            assertAtRest("$what, $t")
        }
    }

    @Test
    fun withoutAnAdapterTheMenuRests() {
        launch()
        assertEachTabAtRest("no adapter")
        closeTheMenu()
        assertAtRest("no adapter, closed")
    }

    /** (The Spectrum tab has the radio sweep: its graph is another at every poll.) */
    @Test
    fun withNoPictureTheMenuRests() {
        running()
        assertEachTabAtRest("no picture", Tab.entries - Tab.SPECTRUM)
        closeTheMenu()
        assertAtRest("no picture, closed")
    }

    @Test
    fun overAPictureThatIsFineTheMenuRests() {
        running()
        fake.locked = true
        assertEachTabAtRest("a picture", Tab.entries - Tab.SPECTRUM)
        closeTheMenu()
        assertAtRest("flying")
    }
}
